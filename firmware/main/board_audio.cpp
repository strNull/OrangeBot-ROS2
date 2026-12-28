#include "board_audio.hpp"
#include "legacy/capture.h"

#include <algorithm>
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

namespace board {
namespace {
// Same TX pinout, Philips format, DMA geometry and default gain as the
// original OrangeBot audio_playback. The whole reply is already in memory.
constexpr char kTag[] = "board_audio";
constexpr uint32_t kRate = mic_smoke::kRate;
constexpr uint32_t kFrames = 256, kDmaCount = 6;
constexpr size_t kStereoBytes = kFrames * 4;
constexpr gpio_num_t kBclk = GPIO_NUM_15, kWs = GPIO_NUM_16, kDout = GPIO_NUM_17;
static_assert(kRate == 16000 && mic_smoke::kPcmBytes == 64000);

bool initialized = false;
std::atomic<bool> healthy{false};
portMUX_TYPE tx_lock = portMUX_INITIALIZER_UNLOCKED;
struct Progress {
    uint32_t sent = 0;
    bool bad = false;
} progress; // ISR storage survives even a failed channel teardown.

bool IRAM_ATTR sent(i2s_chan_handle_t, i2s_event_data_t *event, void *)
{
    portENTER_CRITICAL_ISR(&tx_lock);
    ++progress.sent;
    if (!event || !event->dma_buf || event->size != kStereoBytes) progress.bad = true;
    portEXIT_CRITICAL_ISR(&tx_lock);
    return false;
}

bool park_tx()
{
    bool ok = true;
    for (const auto pin : {kBclk, kWs, kDout}) {
        if (gpio_reset_pin(pin) != ESP_OK) ok = false;
        if (gpio_set_level(pin, 0) != ESP_OK) ok = false;
        if (gpio_set_direction(pin, GPIO_MODE_OUTPUT) != ESP_OK) ok = false;
        if (gpio_set_level(pin, 0) != ESP_OK) ok = false;
    }
    return ok;
}

bool prepare_tx(i2s_chan_handle_t channel)
{
    i2s_std_config_t standard{};
    standard.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(kRate);
    standard.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
    standard.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_16BIT;
    standard.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    standard.gpio_cfg.bclk = kBclk;
    standard.gpio_cfg.ws = kWs;
    standard.gpio_cfg.dout = kDout;
    standard.gpio_cfg.din = I2S_GPIO_UNUSED;
    if (i2s_channel_init_std_mode(channel, &standard) != ESP_OK) return false;
    i2s_chan_info_t info{};
    if (i2s_channel_get_info(channel, &info) != ESP_OK ||
        info.total_dma_buf_size != kDmaCount * kStereoBytes || info.bclk_hz != kRate * 32) return false;
    i2s_event_callbacks_t callbacks{};
    callbacks.on_sent = sent;
    if (i2s_channel_register_event_callback(channel, &callbacks, nullptr) != ESP_OK) return false;
    // Fill every descriptor. Each subsequent full-block write must consume
    // one actual completion from the SDK's recycle queue.
    const uint8_t zeros[kStereoBytes]{};
    for (uint32_t i = 0; i < kDmaCount; ++i) {
        size_t loaded = 0;
        if (i2s_channel_preload_data(channel, zeros, sizeof(zeros), &loaded) != ESP_OK ||
            loaded != sizeof(zeros)) return false;
    }
    portENTER_CRITICAL(&tx_lock);
    progress = {};
    portEXIT_CRITICAL(&tx_lock);
    return true;
}

bool play_blocks(i2s_chan_handle_t channel, const uint8_t *pcm, size_t bytes,
                 const std::atomic<bool> &stop, int64_t deadline)
{
    uint32_t writes = 0;
    // First extra ring waits for all PCM descriptors to complete. The second
    // proves 96 ms of zeros followed the last PCM DMA EOF (TX FIFO drain).
    uint32_t tail = 2 * kDmaCount;
    while (bytes || tail) {
        if (stop.load() || esp_timer_get_time() >= deadline) return false;
        alignas(4) int16_t stereo[kFrames * 2]{};
        const size_t frames = std::min(size_t{kFrames}, bytes / 2);
        for (size_t i = 0; i < frames; ++i) {
            const int16_t sample = static_cast<int16_t>(pcm[0] | (uint16_t{pcm[1]} << 8));
            stereo[2 * i] = stereo[2 * i + 1] = sample / 10;
            pcm += 2;
        }
        if (!frames) --tail;
        bytes -= frames * 2;
        size_t written = 0;
        if (i2s_channel_write(channel, stereo, sizeof(stereo), &written, 50) != ESP_OK ||
            written != sizeof(stereo)) return false;
        ++writes;
        portENTER_CRITICAL(&tx_lock);
        const Progress observed = progress;
        portEXIT_CRITICAL(&tx_lock);
        // Abort on an unexpected descriptor or lag well before a six-slot
        // ring could replay stale data. Auto-clear sends silence on starvation.
        if (observed.bad || observed.sent < writes || observed.sent - writes > 2) return false;
    }
    return true;
}
} // namespace

bool init_audio()
{
    if (!initialized) {
        initialized = true;
        healthy.store(park_tx());
    }
    return audio_healthy();
}

bool audio_healthy() { return healthy.load(); }

bool capture(uint8_t *pcm, size_t capacity, const std::atomic<bool> &stop)
{
    if (!audio_healthy() || !pcm || capacity < mic_smoke::kPcmBytes || stop.load()) return false;
    mic_smoke::Recording recording{pcm, capacity};
    const auto result = mic_smoke::capture_once(recording, stop);
    if (result.cleanup_error != ESP_OK) healthy.store(false);
    if (result.outcome != mic_smoke::Outcome::captured || !audio_healthy()) {
        ESP_LOGW(kTag, "RX %s at %s, cleanup=%d", mic_smoke::outcome_name(result.outcome),
                 result.phase, result.cleanup_error);
        return false;
    }
    return result.captured_frames == mic_smoke::kCaptureFrames && !stop.load();
}

bool play(const uint8_t *pcm, size_t bytes, const std::atomic<bool> &stop)
{
    if (!audio_healthy() || !pcm || !bytes || bytes % 2 || bytes > 10 * kRate * 2 || stop.load()) return false;
    const int64_t deadline = esp_timer_get_time() + int64_t(bytes / 2) * 1000000 / kRate + 1200000;
    i2s_chan_config_t config = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    config.dma_desc_num = kDmaCount;
    config.dma_frame_num = kFrames;
    config.auto_clear_before_cb = false;
    config.auto_clear_after_cb = true;
    i2s_chan_handle_t tx = nullptr;
    if (i2s_new_channel(&config, &tx, nullptr) != ESP_OK) return false;
    const bool running = prepare_tx(tx) && !stop.load() && esp_timer_get_time() < deadline &&
                         i2s_channel_enable(tx) == ESP_OK;
    const bool drained = running && play_blocks(tx, pcm, bytes, stop, deadline);
    // Deliberate short circuit. Never delete a live channel or remap live pins.
    if ((running && i2s_channel_disable(tx) != ESP_OK) || i2s_del_channel(tx) != ESP_OK || !park_tx()) {
        healthy.store(false);
        ESP_LOGE(kTag, "TX cleanup uncertain, audio locked until reboot");
        return false;
    }
    return drained && !stop.load() && esp_timer_get_time() < deadline;
}
} // namespace board
