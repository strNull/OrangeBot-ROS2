// Native test shim. No emulation of XRCE, FreeRTOS or I2S.
#include "../firmware/main/transfer.hpp"

using namespace orangebot;
static Transfer tx;
static uint8_t clip[kMaxReply];

extern "C" {
void begin_turn(uint32_t id, int now)
{
    tx = Transfer{};
    tx.begin(id, now);
    tx.audio_finished(true, now);
}

int phase() { return static_cast<int>(tx.phase()); }
uint32_t received() { return tx.received(); }
int upload(int now) { return tx.upload_due(now) ? static_cast<int>(tx.sent()) : -1; }
void ack(uint32_t id, uint32_t next, int abort, int now)
{
    tx.control(id, next, abort != 0, now);
}

void downlink(uint32_t id, uint32_t offset, uint32_t total, const uint8_t *pcm, int now)
{
    uint8_t frame[kPayload];
    std::memcpy(frame, pcm, kPayload);
    tx.receive(id, offset, total, frame, clip, now);
}

const uint8_t *reply() { return clip; }
void finish(int now) { tx.audio_finished(true, now); }
}
