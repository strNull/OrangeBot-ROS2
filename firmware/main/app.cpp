#include "board_audio.hpp"
#include "legacy/wifi_manager.h"
#include "transfer.hpp"

#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include <orangebot_interfaces/msg/audio_frame.h>
#include <orangebot_interfaces/msg/control.h>
#include <orangebot_interfaces/msg/device_state.h>
#include <rcl/error_handling.h>
#include <rcl/rcl.h>
#include <rclc/executor.h>
#include <rclc/rclc.h>
#include <rmw_microros/rmw_microros.h>

namespace {
using namespace orangebot;
using Frame = orangebot_interfaces__msg__AudioFrame;
using Control = orangebot_interfaces__msg__Control;
using State = orangebot_interfaces__msg__DeviceState;
static_assert(sizeof(Frame::pcm) == kPayload);
constexpr char kTag[] = "orangebot";
constexpr auto kButton = GPIO_NUM_0;
int64_t now_ms() { return esp_timer_get_time() / 1000; }

// A single PSRAM buffer is lent to the I2S owner by the request queue.
// Even after a disconnect, reuse requires the corresponding completion.
uint8_t *clip;
QueueHandle_t requests, completions;
std::atomic<bool> stop{false};

void audio_task(void *)
{
    bool ok = board::init_audio();
    xQueueSend(completions, &ok, portMAX_DELAY);
    for (;;) {
        uint32_t bytes = 0; // zero requests capture, nonzero requests playback
        if (xQueueReceive(requests, &bytes, portMAX_DELAY) != pdTRUE) continue;
        ok = bytes ? board::play(clip, bytes, stop) : board::capture(clip, kCaptureBytes, stop);
        xQueueSend(completions, &ok, portMAX_DELAY);
    }
}

// The ROS task owns the following state across Agent reconnections.
Transfer turn;
bool audio_busy = false;
bool send_state = true;

void update_audio(Button &button, int64_t now)
{
    turn.expire(now);
    if (audio_busy) {
        if (!turn.active()) stop.store(true);
        bool ok = false;
        if (xQueueReceive(completions, &ok, 0) == pdTRUE) {
            audio_busy = false;
            turn.audio_finished(ok, now);
        }
    }
    const bool available = !audio_busy && !turn.active() && board::audio_healthy();
    if (button.press(gpio_get_level(kButton) == 0, available, now)) {
        uint32_t id;
        do { id = esp_random(); } while (!id || id == turn.id());
        turn.begin(id, now);
    }
    if (!audio_busy && (turn.phase() == Phase::Recording || turn.phase() == Phase::Playing)) {
        const uint32_t bytes = turn.received();
        stop.store(false);
        audio_busy = xQueueSend(requests, &bytes, 0) == pdTRUE;
        if (!audio_busy) turn.fail();
    }
}

void on_control(const void *data)
{
    const auto &msg = *static_cast<const Control *>(data);
    turn.control(msg.turn, msg.next_offset, msg.abort, now_ms());
}

void on_downlink(const void *data)
{
    const auto &msg = *static_cast<const Frame *>(data);
    if (msg.turn != turn.id() || !msg.turn) return;
    turn.receive(msg.turn, msg.offset, msg.total, msg.pcm, clip, now_ms());
    send_state = true; // also ACK a retry of the final frame while playing
}

void cleanup_result(rcl_ret_t result)
{
    if (result != RCL_RET_OK) {
        ESP_LOGW(kTag, "ROS cleanup returned %d", static_cast<int>(result));
        rcl_reset_error();
    }
}

// Each connection owns its handles and fixed-size message storage. Only
// successfully initialized handles are finalized, in reverse dependency order.
class Session {
    enum Stage { Empty, Options, Support, Node, Uplink, Status, ControlSub, Downlink, Executor };
    Stage stage = Empty;
    rcl_allocator_t allocator = rcl_get_default_allocator();
    rcl_init_options_t options = rcl_get_zero_initialized_init_options();
    rclc_support_t support{};
    rcl_node_t node = rcl_get_zero_initialized_node();
    rcl_publisher_t uplink = rcl_get_zero_initialized_publisher();
    rcl_publisher_t status = rcl_get_zero_initialized_publisher();
    rcl_subscription_t control = rcl_get_zero_initialized_subscription();
    rcl_subscription_t downlink = rcl_get_zero_initialized_subscription();
    rclc_executor_t executor = rclc_executor_get_zero_initialized_executor();
    Frame incoming{}, outgoing{};
    Control command{};

public:
    bool open()
    {
        if (rcl_init_options_init(&options, allocator) != RCL_RET_OK) return false;
        stage = Options;
        auto *rmw = rcl_init_options_get_rmw_init_options(&options);
        if (!rmw || rmw_uros_options_set_udp_address(CONFIG_MICRO_ROS_AGENT_IP,
                    CONFIG_MICRO_ROS_AGENT_PORT, rmw) != RMW_RET_OK ||
            rmw_uros_ping_agent_options(250, 2, rmw) != RMW_RET_OK) return false;
        if (rclc_support_init_with_options(&support, 0, nullptr, &options, &allocator) != RCL_RET_OK) {
            // Clock creation can fail after rcl_init has succeeded.
            if (rcl_context_is_valid(&support.context)) stage = Support;
            return false;
        }
        stage = Support;
        if (rclc_node_init_default(&node, "orangebot_device", "", &support) != RCL_RET_OK) return false;
        stage = Node;
        const auto *frame_type = ROSIDL_GET_MSG_TYPE_SUPPORT(orangebot_interfaces, msg, AudioFrame);
        if (rclc_publisher_init_best_effort(&uplink, &node, frame_type,
                "/orangebot/uplink") != RCL_RET_OK) return false;
        stage = Uplink;
        if (rclc_publisher_init_best_effort(&status, &node,
                ROSIDL_GET_MSG_TYPE_SUPPORT(orangebot_interfaces, msg, DeviceState),
                "/orangebot/device_state") != RCL_RET_OK) return false;
        stage = Status;
        if (rclc_subscription_init_best_effort(&control, &node,
                ROSIDL_GET_MSG_TYPE_SUPPORT(orangebot_interfaces, msg, Control),
                "/orangebot/control") != RCL_RET_OK) return false;
        stage = ControlSub;
        if (rclc_subscription_init_best_effort(&downlink, &node, frame_type,
                "/orangebot/downlink") != RCL_RET_OK) return false;
        stage = Downlink;
        if (rclc_executor_init(&executor, &support.context, 2, &allocator) != RCL_RET_OK) return false;
        stage = Executor;
        return rclc_executor_add_subscription(&executor, &control, &command,
                   on_control, ON_NEW_DATA) == RCL_RET_OK &&
               rclc_executor_add_subscription(&executor, &downlink, &incoming,
                   on_downlink, ON_NEW_DATA) == RCL_RET_OK;
    }

    ~Session()
    {
        rcl_reset_error();
        if (stage >= Support) {
            auto *ctx = rcl_context_get_rmw_context(&support.context);
            if (ctx) rmw_uros_set_context_entity_destroy_session_timeout(ctx, 0);
        }
        if (stage >= Executor) cleanup_result(rclc_executor_fini(&executor));
        if (stage >= Downlink) cleanup_result(rcl_subscription_fini(&downlink, &node));
        if (stage >= ControlSub) cleanup_result(rcl_subscription_fini(&control, &node));
        if (stage >= Status) cleanup_result(rcl_publisher_fini(&status, &node));
        if (stage >= Uplink) cleanup_result(rcl_publisher_fini(&uplink, &node));
        if (stage >= Node) cleanup_result(rcl_node_fini(&node));
        if (stage >= Support) cleanup_result(rclc_support_fini(&support));
        if (stage >= Options) cleanup_result(rcl_init_options_fini(&options));
    }

    void run()
    {
        Button button;
        State state{};
        int64_t heartbeat = 0, ping = now_ms() + 1000;
        ESP_LOGI(kTag, "Agent connected. Release BOOT, then press for one recording.");
        while (wifi_manager::is_connected()) {
            if (now_ms() >= ping) {
                // Once connected, ping uses the current XRCE session.
                if (rmw_uros_ping_agent(100, 3) != RMW_RET_OK) break;
                ping = now_ms() + 1000;
            }
            const auto result = rclc_executor_spin_some(&executor, RCL_MS_TO_NS(5));
            if ((result != RCL_RET_OK && result != RCL_RET_TIMEOUT) || !wifi_manager::is_connected()) break;
            const int64_t now = now_ms();
            update_audio(button, now);
            const auto phase = static_cast<uint8_t>(turn.phase());
            if (state.phase != phase || state.turn != turn.id()) {
                ESP_LOGI(kTag, "phase=%u, errors=%lu", static_cast<unsigned>(phase),
                         static_cast<unsigned long>(turn.errors()));
                send_state = true;
            }
            if (send_state || now >= heartbeat) {
                state.turn = turn.id();
                state.phase = phase;
                state.errors = turn.errors();
                state.next_offset = turn.received();
                if (rcl_publish(&status, &state, nullptr) != RCL_RET_OK) break;
                heartbeat = now + 1000;
                send_state = false;
            }
            if (turn.upload_due(now)) {
                outgoing.turn = turn.id();
                outgoing.total = kCaptureBytes;
                outgoing.offset = turn.sent();
                std::memcpy(outgoing.pcm, clip + outgoing.offset, kPayload);
                if (rcl_publish(&uplink, &outgoing, nullptr) != RCL_RET_OK) break;
            }
            vTaskDelay(1);
        }
        stop.store(true);
        turn.fail();
        ESP_LOGW(kTag, "Link lost, cancelling active audio");
    }
};

void ros_task(void *)
{
    for (;;) {
        if (wifi_manager::is_connected()) {
            Session session;
            if (session.open()) session.run();
            else ESP_LOGW(kTag, "Agent or entity setup unavailable, retrying");
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
} // namespace

extern "C" void app_main()
{
    // Never erase a previous firmware's NVS to recover from an init failure.
    if (nvs_flash_init() != ESP_OK) {
        ESP_LOGE(kTag, "NVS unavailable, stopping without erasing");
        return;
    }
    gpio_config_t input{};
    input.pin_bit_mask = 1ULL << kButton;
    input.mode = GPIO_MODE_INPUT;
    input.pull_up_en = GPIO_PULLUP_ENABLE;
    clip = static_cast<uint8_t *>(heap_caps_malloc(orangebot::kMaxReply, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    requests = xQueueCreate(1, sizeof(uint32_t));
    completions = xQueueCreate(1, sizeof(bool));
    if (gpio_config(&input) != ESP_OK || !clip || !requests || !completions ||
        xTaskCreate(audio_task, "orange_audio", 8192, nullptr, 6, nullptr) != pdPASS) {
        ESP_LOGE(kTag, "Cannot prepare GPIO, PSRAM or audio task");
        return;
    }
    bool ready = false;
    // Stop-and-wait is latency sensitive. Avoid waiting for a beacon on
    // each ACK on this externally powered development board.
    if (xQueueReceive(completions, &ready, pdMS_TO_TICKS(2000)) != pdTRUE || !ready ||
        orangebot::wifi_manager::start() != ESP_OK ||
        esp_wifi_set_ps(WIFI_PS_NONE) != ESP_OK ||
        xTaskCreate(ros_task, "orange_ros", 16384, nullptr, 4, nullptr) != pdPASS) {
        ESP_LOGE(kTag, "Audio, Wi-Fi or ROS startup failed, microphone disabled");
    }
}
