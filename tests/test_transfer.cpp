#include "../firmware/main/transfer.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>

using namespace orangebot;

namespace {
constexpr uint32_t kId = 41;
uint8_t pcm[kPayload]{};
std::array<uint8_t, kMaxReply + 1> clip;

// Finish one upload, including lost and duplicated ACKs.
Transfer waiting()
{
    Transfer tx;
    assert(!tx.begin(0, 0));
    assert(tx.begin(kId, 0));
    assert(!tx.begin(kId + 1, 10));
    assert(!tx.upload_due(500));
    tx.audio_finished(true, 3000);
    tx.control(kId, kPayload, false, 3000); // ACK before first transmission
    for (uint32_t offset = 0; offset < kCaptureBytes; offset += kPayload) {
        const int64_t now = 3000 + offset;
        assert(tx.sent() == offset && tx.upload_due(now));
        assert(!tx.upload_due(now + 99) && tx.upload_due(now + 100));
        tx.control(kId, offset, false, now + 110);
        tx.control(kId + 1, offset + kPayload, false, now + 120);
        tx.control(kId, offset + kPayload + 1, false, now + 130);
        tx.receive(kId, 0, 2, pcm, clip.data(), now + 140);
        assert(tx.phase() == Phase::Uploading && tx.sent() == offset);
        tx.control(kId, offset + kPayload, false, now + 150);
    }
    assert(tx.phase() == Phase::Waiting && tx.sent() == kCaptureBytes);
    assert(!tx.upload_due(67000));
    return tx;
}

void receive_and_play_once()
{
    Transfer tx = waiting();
    clip.fill(7);
    pcm[0] = 11;
    const uint32_t size = kPayload + 2;
    for (uint32_t invalid : {0u, 1u, kMaxReply + 2, UINT32_MAX}) {
        tx.receive(kId, 0, invalid, pcm, clip.data(), 67000);
    }
    tx.receive(kId - 1, 0, size, pcm, clip.data(), 67000);
    tx.receive(kId, kPayload, size, pcm, clip.data(), 67000);
    assert(tx.phase() == Phase::Waiting && tx.received() == 0 && clip[0] == 7);
    tx.receive(kId, 0, size, pcm, clip.data(), 67001);
    assert(tx.phase() == Phase::Receiving && tx.received() == kPayload && clip[0] == 11);

    pcm[0] = 22;
    tx.receive(kId, 0, size, pcm, clip.data(), 67002); // no overwrite
    tx.receive(kId, kPayload, size + 2, pcm, clip.data(), 67003);
    pcm[2] = 1;
    tx.receive(kId, kPayload, size, pcm, clip.data(), 67004); // nonzero padding
    assert(tx.received() == kPayload && clip[0] == 11 && clip[kPayload] == 7);
    pcm[2] = 0;
    tx.receive(kId, kPayload, size, pcm, clip.data(), 67005);
    assert(tx.phase() == Phase::Playing && tx.received() == size);
    assert(clip[kPayload] == 22 && clip[size] == 7);
    pcm[0] = 33;
    tx.receive(kId, kPayload, size, pcm, clip.data(), 67006);
    assert(clip[kPayload] == 22);
    tx.audio_finished(true, 68000);
    tx.receive(kId, kPayload, size, pcm, clip.data(), 68001);
    tx.control(kId, 0, true, 68002);
    assert(tx.phase() == Phase::Done && tx.received() == size && tx.errors() == 0);
    assert(!tx.begin(kId, 69000) && tx.begin(kId + 1, 69000));
    assert(tx.sent() == 0 && tx.received() == 0);
}

void max_size()
{
    auto tx = waiting();
    clip.fill(7);
    std::fill_n(pcm, kPayload, 19);
    for (uint32_t offset = 0; offset < kMaxReply; offset += kPayload) {
        tx.receive(kId, offset, kMaxReply, pcm, clip.data(), 67000 + offset / 10);
    }
    assert(tx.received() == kMaxReply && tx.phase() == Phase::Playing);
    assert(clip[kMaxReply - 1] == 19 && clip.back() == 7);
    tx.audio_finished(false, 110000);
    assert(tx.phase() == Phase::Failed && tx.errors() == 1);
}

void expiry_and_cancel()
{
    Transfer tx;
    assert(tx.begin(1, 0));
    tx.control(2, 0, true, 5);
    assert(tx.phase() == Phase::Recording);
    tx.control(1, 0, true, 6);
    tx.audio_finished(true, 7);
    assert(tx.phase() == Phase::Failed && tx.errors() == 1);
    assert(tx.begin(2, 10));
    tx.audio_finished(true, 1000);
    assert(tx.upload_due(1001) && tx.upload_due(5999));
    tx.control(2, kPayload, false, 6000); // late progress cannot revive a turn
    assert(tx.phase() == Phase::Failed && tx.errors() == 2);

    tx = waiting();
    tx.receive(kId, 0, 800, pcm, clip.data(), 68000);
    tx.receive(kId, 0, 800, pcm, clip.data(), 72999);
    tx.expire(73000);
    assert(tx.phase() == Phase::Failed && tx.received() == kPayload);

    tx = waiting();
    tx.expire(149999);
    assert(tx.phase() == Phase::Waiting);
    tx.expire(150000);
    assert(tx.phase() == Phase::Failed);

    assert(tx.begin(10, 200000));
    tx.audio_finished(true, 201000);
    for (uint32_t next = kPayload; next <= kCaptureBytes; next += kPayload) {
        assert(tx.upload_due(201000));
        tx.control(10, next, false, 201000);
    }
    tx.expire(290999);
    assert(tx.phase() == Phase::Waiting);
    tx.expire(291000);
    assert(tx.phase() == Phase::Failed);
}

void require_fresh_press()
{
    Button button;
    assert(!button.press(true, true, 500));
    assert(!button.press(false, true, 501));
    assert(!button.press(true, true, 510));
    assert(!button.press(true, true, 550));
    assert(!button.press(false, true, 551));
    assert(!button.press(false, true, 591));
    assert(!button.press(true, true, 600));
    assert(!button.press(true, true, 639));
    assert(button.press(true, true, 640));
    assert(!button.press(true, true, 700));
    assert(!button.press(false, false, 800));
    assert(!button.press(true, false, 900));
    assert(!button.press(true, true, 1000));
}
} // namespace

int main()
{
    receive_and_play_once();
    max_size();
    expiry_and_cancel();
    require_fresh_press();
    std::puts("OrangeBot device transfer tests passed");
}
