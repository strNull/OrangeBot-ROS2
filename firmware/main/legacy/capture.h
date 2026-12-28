#pragma once
#include <atomic>
#include "esp_err.h"
#include "mic_config.h"
namespace mic_smoke {
struct SlotStats {
    int32_t minimum = 0, maximum = 0;
    uint32_t nonzero = 0, low_byte_nonzero = 0;
    int64_t sum = 0;
};
struct Recording {
    // ROS port: borrow the audio owner's PSRAM instead of duplicating the clip.
    uint8_t *pcm;
    size_t capacity;
    uint8_t raw[kRawBytes]{};
    SlotStats slots[2]{};
};
enum class Outcome { captured, stopped, timed_out, failed };
struct Result {
    Outcome outcome = Outcome::failed;
    const char *phase = "prepare";
    esp_err_t error = ESP_OK, cleanup_error = ESP_OK;
    uint32_t discarded_frames = 0, captured_frames = 0, dma_events = 0;
    int64_t elapsed_ms = 0;
};
const char *outcome_name(Outcome outcome);
int32_t signed24(uint32_t word);
int16_t pcm16(uint32_t word);
// Run on the capture worker. Hooks must return promptly and never block.
// active precedes the first retained PCM; finished precedes RX cleanup, and
// is called only when active was called. Neither is called during warmup.
using CaptureHook = void (*)(void *);
Result capture_once(Recording &recording, const std::atomic<bool> &stop,
                    CaptureHook active = nullptr, CaptureHook finished = nullptr,
                    void *context = nullptr);
} // namespace mic_smoke
