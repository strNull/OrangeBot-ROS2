#include "capture.h"
#include <algorithm>
#include <cstring>
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

namespace mic_smoke {
namespace {
constexpr gpio_num_t kBclk = GPIO_NUM_4, kWs = GPIO_NUM_5, kDin = GPIO_NUM_6;
i2s_chan_handle_t channel = nullptr;
portMUX_TYPE observation_lock = portMUX_INITIALIZER_UNLOCKED;
struct Observation { uint32_t received = 0, consumed = 0; bool bad = false; } observation;

bool IRAM_ATTR received(i2s_chan_handle_t, i2s_event_data_t *event, void *)
{
    portENTER_CRITICAL_ISR(&observation_lock);
    ++observation.received;
    if (!event || !event->dma_buf || event->size != kDmaBlockBytes ||
        observation.received - observation.consumed > 2) observation.bad = true;
    portEXIT_CRITICAL_ISR(&observation_lock);
    return false;
}
bool IRAM_ATTR overflow(i2s_chan_handle_t, i2s_event_data_t *, void *)
{
    portENTER_CRITICAL_ISR(&observation_lock);
    observation.bad = true;
    portEXIT_CRITICAL_ISR(&observation_lock);
    return false;
}
Observation progress()
{
    portENTER_CRITICAL(&observation_lock);
    const Observation copy = observation;
    portEXIT_CRITICAL(&observation_lock);
    return copy;
}
void consume(size_t bytes)
{
    portENTER_CRITICAL(&observation_lock);
    observation.consumed = static_cast<uint32_t>(bytes / kDmaBlockBytes);
    if (observation.consumed > observation.received) observation.bad = true;
    portEXIT_CRITICAL(&observation_lock);
}
int64_t now_ms() { return esp_timer_get_time() / 1000; }
esp_err_t quiet_pins()
{
    esp_err_t first = ESP_OK;
    for (const gpio_num_t pin : {kBclk, kWs}) {
        for (const esp_err_t e : {gpio_reset_pin(pin), gpio_set_level(pin, 0),
                gpio_set_direction(pin, GPIO_MODE_OUTPUT), gpio_set_level(pin, 0)}) {
            if (first == ESP_OK && e != ESP_OK) first = e;
        }
    }
    for (const esp_err_t e : {gpio_reset_pin(kDin), gpio_set_direction(kDin, GPIO_MODE_INPUT),
            gpio_set_pull_mode(kDin, GPIO_PULLDOWN_ONLY)}) {
        if (first == ESP_OK && e != ESP_OK) first = e;
    }
    return first;
}
void stats(SlotStats &s, uint32_t word, bool first)
{
    const int32_t value = signed24(word);
    if (first) s.minimum = s.maximum = value;
    else { s.minimum = std::min(s.minimum, value); s.maximum = std::max(s.maximum, value); }
    s.nonzero += value != 0;
    s.low_byte_nonzero += (word & 255u) != 0;
    s.sum += value;
}
} // namespace

int32_t signed24(uint32_t word)
{
    const uint32_t top = word >> 8;
    return static_cast<int32_t>(top) - ((top & 0x800000u) ? 0x1000000 : 0);
}
int16_t pcm16(uint32_t word)
{
    // Drop the lower eight valid bits. Avoid implementation-defined signed shifts.
    const uint32_t top = word >> 16;
    return static_cast<int16_t>(static_cast<int32_t>(top) - ((top & 0x8000u) ? 0x10000 : 0));
}
const char *outcome_name(Outcome outcome)
{
    switch (outcome) {
    case Outcome::captured: return "captured";
    case Outcome::stopped: return "stopped";
    case Outcome::timed_out: return "timed_out";
    case Outcome::failed: return "failed";
    }
    return "failed";
}

Result capture_once(Recording &recording, const std::atomic<bool> &stop,
                    CaptureHook active, CaptureHook finished, void *context)
{
    Result result{};
    const int64_t started = now_ms();
    if (channel) { result.phase = "prior_cleanup"; result.error = ESP_ERR_INVALID_STATE; return result; }
    if (stop.load()) { result.phase = "before_prepare"; result.outcome = Outcome::stopped; return result; }
    if (!recording.pcm || recording.capacity < kPcmBytes) {
        result.error = ESP_ERR_INVALID_SIZE;
        return result;
    }
    std::memset(recording.pcm, 0, kPcmBytes);
    std::memset(recording.raw, 0, sizeof(recording.raw));
    recording.slots[0] = {}; recording.slots[1] = {};
    portENTER_CRITICAL(&observation_lock);
    observation = {};
    portEXIT_CRITICAL(&observation_lock);
    bool running = false, active_called = false;
    auto finish = [&] {
        if (active_called) {
            active_called = false;
            if (finished) finished(context);
        }
        if (channel && running) {
            const esp_err_t e = i2s_channel_disable(channel);
            if (e == ESP_OK) running = false;
            else result.cleanup_error = e;
        }
        if (channel && !running) {
            const esp_err_t e = i2s_del_channel(channel);
            if (e == ESP_OK) channel = nullptr;
            else if (result.cleanup_error == ESP_OK) result.cleanup_error = e;
        }
        // Never remap GPIOs owned by a channel that could still be running.
        if (!channel) {
            const esp_err_t quiet = quiet_pins();
            if (result.cleanup_error == ESP_OK) result.cleanup_error = quiet;
        }
        const Observation p = progress();
        result.dma_events = p.received;
        result.elapsed_ms = now_ms() - started;
        if (result.error == ESP_OK && p.bad && result.outcome == Outcome::captured) {
            result.error = ESP_ERR_INVALID_SIZE; result.phase = "rx_integrity"; result.outcome = Outcome::failed;
        }
        if (result.error == ESP_OK && result.cleanup_error != ESP_OK) {
            result.error = result.cleanup_error; result.phase = "cleanup"; result.outcome = Outcome::failed;
        }
        return result;
    };
    auto interrupted = [&] {
        if (stop.load()) { result.outcome = Outcome::stopped; return true; }
        if (now_ms() - started >= kCaptureBudgetMs) {
            result.outcome = Outcome::timed_out; result.error = ESP_ERR_TIMEOUT; return true;
        }
        if (progress().bad) { result.error = ESP_ERR_INVALID_SIZE; result.phase = "rx_integrity"; return true; }
        return false;
    };

    i2s_chan_config_t config = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    config.dma_desc_num = kDmaCount;
    config.dma_frame_num = kDmaFrames;
    result.error = i2s_new_channel(&config, nullptr, &channel);
    if (result.error != ESP_OK) return finish();
    i2s_std_config_t standard{};
    standard.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(kRate);
    standard.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO);
    standard.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT;
    standard.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    standard.gpio_cfg.bclk = kBclk; standard.gpio_cfg.ws = kWs;
    standard.gpio_cfg.din = kDin; standard.gpio_cfg.dout = I2S_GPIO_UNUSED;
    result.error = i2s_channel_init_std_mode(channel, &standard);
    if (result.error != ESP_OK) return finish();
    result.error = gpio_set_pull_mode(kDin, GPIO_PULLDOWN_ONLY);
    if (result.error != ESP_OK) { result.phase = "din_bias"; return finish(); }
    i2s_chan_info_t info{};
    result.error = i2s_channel_get_info(channel, &info);
    if (result.error != ESP_OK) return finish();
    if (info.total_dma_buf_size != kDmaBytes || info.bclk_hz != kRate * 64) {
        result.error = ESP_ERR_INVALID_SIZE; result.phase = "dma_or_clock_layout"; return finish();
    }
    i2s_event_callbacks_t callbacks{};
    callbacks.on_recv = received; callbacks.on_recv_q_ovf = overflow;
    result.error = i2s_channel_register_event_callback(channel, &callbacks, nullptr);
    if (result.error != ESP_OK) return finish();
    if (interrupted()) return finish();
    result.error = i2s_channel_enable(channel);
    if (result.error != ESP_OK) return finish();
    running = true;
    alignas(4) uint32_t words[kDmaFrames * 2];
    size_t total_read = 0;
    for (unsigned phase = 0; phase < 2; ++phase) {
        const uint32_t target = phase == 0 ? kDiscardFrames : kCaptureFrames;
        uint32_t done = 0;
        result.phase = phase == 0 ? "discard" : "record";
        while (done < target) {
            if (interrupted()) return finish();
            const size_t request = std::min(kDmaFrames, target - done) * size_t{8};
            size_t got = 0;
            result.error = i2s_channel_read(channel, words, request, &got, kReadTimeoutMs);
            if (got > request || got % 8 != 0) { result.error = ESP_ERR_INVALID_SIZE; return finish(); }
            if (result.error != ESP_OK) {
                if (result.error == ESP_ERR_TIMEOUT) result.outcome = Outcome::timed_out;
                return finish();
            }
            if (got == 0) { result.error = ESP_ERR_INVALID_SIZE; return finish(); }
            total_read += got;
            consume(total_read);
            if (interrupted()) return finish();
            const uint32_t frames = static_cast<uint32_t>(got / 8);
            if (phase != 0) {
                if (!active_called && active) {
                    active_called = true;
                    active(context);
                }
                for (uint32_t i = 0; i < frames; ++i) {
                    const uint32_t frame = done + i;
                    const uint16_t sample = static_cast<uint16_t>(pcm16(words[i * 2]));
                    recording.pcm[frame * 2] = static_cast<uint8_t>(sample);
                    recording.pcm[frame * 2 + 1] = static_cast<uint8_t>(sample >> 8);
                    for (unsigned slot = 0; slot < 2; ++slot) {
                        const uint32_t word = words[i * 2 + slot];
                        stats(recording.slots[slot], word, frame == 0);
                        if (frame < kRawFrames) {
                            for (unsigned byte = 0; byte < 4; ++byte)
                                recording.raw[frame * 8 + slot * 4 + byte] = static_cast<uint8_t>(word >> (byte * 8));
                        }
                    }
                }
            }
            done += frames;
            if (phase == 0) result.discarded_frames = done;
            else result.captured_frames = done;
        }
    }
    if (interrupted()) return finish();
    constexpr uint32_t minimum_events = (kDiscardFrames + kCaptureFrames + kDmaFrames - 1) / kDmaFrames;
    if (progress().received < minimum_events || now_ms() - started < (kDiscardFrames + kCaptureFrames) * 1000 / kRate) {
        result.error = ESP_ERR_INVALID_SIZE; result.phase = "capture_timing"; return finish();
    }
    result.outcome = Outcome::captured; result.phase = "capture_complete";
    return finish();
}
} // namespace mic_smoke
