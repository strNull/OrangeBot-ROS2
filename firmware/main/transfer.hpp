#pragma once

#include <cstdint>
#include <cstring>

namespace orangebot {

constexpr uint32_t kPayload = 400;
constexpr uint32_t kCaptureBytes = 64000;
constexpr uint32_t kMaxReply = 320000;
static_assert(kCaptureBytes % kPayload == 0 && kMaxReply >= kCaptureBytes);

// Wire values in DeviceState.msg. One ROS task owns all transitions.
enum class Phase : uint8_t {
    Idle = 0, Recording = 1, Uploading = 2, Waiting = 3,
    Receiving = 4, Playing = 5, Done = 6, Failed = 7
};

class Transfer {
public:
    Phase phase() const { return phase_; }
    uint32_t id() const { return id_; }
    uint32_t sent() const { return sent_; }          // acknowledged upload bytes
    uint32_t received() const { return received_; }  // contiguous reply bytes
    uint32_t errors() const { return errors_; }
    bool active() const { return phase_ >= Phase::Recording && phase_ <= Phase::Playing; }

    bool begin(uint32_t id, int64_t now)
    {
        if (active() || !id || id == id_) return false;
        id_ = id;
        sent_ = received_ = total_ = 0;
        in_flight_ = false;
        started_ = progress_ = now;
        phase_ = Phase::Recording;
        return true;
    }

    void fail()
    {
        if (!active()) return;
        ++errors_;
        phase_ = Phase::Failed;
    }

    void expire(int64_t now)
    {
        const int64_t limit = phase_ == Phase::Waiting ? 90000 :
                              phase_ == Phase::Playing ? 15000 : 5000;
        if (now - started_ >= 150000 || now - progress_ >= limit) fail();
    }

    void audio_finished(bool ok, int64_t now)
    {
        expire(now);
        if (phase_ != Phase::Recording && phase_ != Phase::Playing) return;
        if (!ok) return fail();
        phase_ = phase_ == Phase::Recording ? Phase::Uploading : Phase::Done;
        progress_ = now;
    }

    // Call once per send attempt. Retransmissions do not extend any deadline.
    bool upload_due(int64_t now)
    {
        expire(now);
        if (phase_ != Phase::Uploading || (in_flight_ && now < retry_)) return false;
        in_flight_ = true;
        retry_ = now + 100;
        return true;
    }

    void control(uint32_t id, uint32_t next, bool abort, int64_t now)
    {
        expire(now);
        if (id != id_) return;
        if (abort) return fail();
        if (phase_ != Phase::Uploading || !in_flight_ || next != sent_ + kPayload) return;
        in_flight_ = false;
        sent_ = next;
        progress_ = now;
        if (sent_ == kCaptureBytes) phase_ = Phase::Waiting;
    }

    // Ignore stale, malformed or reordered packets. The caller still reports
    // received() on duplicates, including a lost ACK during playback.
    void receive(uint32_t id, uint32_t offset, uint32_t total, const uint8_t (&pcm)[kPayload],
                 uint8_t *buffer, int64_t now)
    {
        expire(now);
        if ((phase_ != Phase::Waiting && phase_ != Phase::Receiving) || id != id_ ||
            offset != received_ || offset >= total || total > kMaxReply || total % 2 ||
            (total_ && total != total_)) return;
        const uint32_t size = total - offset < kPayload ? total - offset : kPayload;
        for (uint32_t i = size; i < kPayload; ++i) {
            if (pcm[i] != 0) return;
        }
        total_ = total;
        std::memcpy(buffer + offset, pcm, size);
        received_ += size;
        progress_ = now;
        phase_ = received_ == total ? Phase::Playing : Phase::Receiving;
    }

private:
    Phase phase_ = Phase::Idle;
    uint32_t id_ = 0, sent_ = 0, received_ = 0, total_ = 0, errors_ = 0;
    int64_t started_ = 0, progress_ = 0, retry_ = 0;
    bool in_flight_ = false;
};

// Construct a fresh instance on each connection. A held BOOT on reconnect
// cannot start a capture. A busy device discards presses instead of queuing.
class Button {
public:
    bool press(bool down, bool available, int64_t now)
    {
        if (!available || down != down_) {
            down_ = down;
            changed_ = now;
            if (!available) armed_ = false;
            return false;
        }
        if (now - changed_ < 40) return false;
        if (!down) armed_ = true;
        if (!down || !armed_) return false;
        armed_ = false;
        return true;
    }

private:
    bool down_ = true, armed_ = false;
    int64_t changed_ = 0;
};

} // namespace orangebot
