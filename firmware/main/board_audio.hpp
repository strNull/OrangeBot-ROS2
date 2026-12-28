#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace board {
// One owner task, half duplex on I2S1. Call init_audio once at boot. An
// uncertain channel/GPIO cleanup locks out both directions until reboot.
bool init_audio();
bool audio_healthy();

// Caller owns the buffer through return, including cancellation. PCM16LE,
// 16 kHz mono. A successful capture writes 64000 bytes after 512 ms warmup.
// Playback accepts up to 320000 bytes (10 s).
bool capture(uint8_t *pcm, size_t capacity, const std::atomic<bool> &stop);
bool play(const uint8_t *pcm, size_t bytes, const std::atomic<bool> &stop);
} // namespace board
