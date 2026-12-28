#include "wifi_manager.h"

#include <algorithm>
#include <cstring>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "sdkconfig.h"

namespace orangebot::wifi_manager {
namespace {
constexpr char kTag[] = "wifi_manager";
constexpr EventBits_t kHasIp = BIT0;
constexpr uint32_t kChanged = BIT0;
constexpr uint32_t kIpLost = BIT1;
EventGroupHandle_t state = nullptr;
TaskHandle_t task = nullptr;
esp_event_handler_instance_t wifi_handler = nullptr;
esp_event_handler_instance_t ip_handler = nullptr;

void on_event(void *, esp_event_base_t base, int32_t id, void *data)
{
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ESP_LOGI(kTag, "DHCP ready");
        xEventGroupSetBits(state, kHasIp);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const auto *event = static_cast<const wifi_event_sta_disconnected_t *>(data);
        xEventGroupClearBits(state, kHasIp);
        ESP_LOGW(kTag, "disconnected, reason=%u", event->reason);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP) {
        xEventGroupClearBits(state, kHasIp);
        ESP_LOGW(kTag, "IP lost; reconnect requested");
        xTaskNotify(task, kChanged | kIpLost, eSetBits);
        return;
    } else if (!(base == WIFI_EVENT && id == WIFI_EVENT_STA_START)) {
        return;
    }
    xTaskNotify(task, kChanged, eSetBits);
}

void run(void *)
{
    uint32_t events = 0;
    uint32_t backoff_ms = 1000;
    xTaskNotifyWait(0, UINT32_MAX, &events, portMAX_DELAY);
    for (;;) {
        if (is_connected()) {
            backoff_ms = 1000;
            events = 0;
            xTaskNotifyWait(0, UINT32_MAX, &events, portMAX_DELAY);
            continue;
        }
        if (events & kIpLost) esp_wifi_disconnect();
        ESP_LOGI(kTag, "connecting to configured AP");
        const esp_err_t err = esp_wifi_connect();
        if (err != ESP_OK) ESP_LOGW(kTag, "connect: %s", esp_err_to_name(err));
        // Association failure is asynchronous; timeout also covers a missed event.
        events = 0;
        xTaskNotifyWait(0, UINT32_MAX, &events, pdMS_TO_TICKS(30000));
        if (is_connected()) continue;
        ESP_LOGW(kTag, "retry in %lu ms", static_cast<unsigned long>(backoff_ms));
        uint32_t extra = 0;
        xTaskNotifyWait(0, UINT32_MAX, &extra, pdMS_TO_TICKS(backoff_ms));
        events |= extra;
        backoff_ms = std::min(backoff_ms * 2, uint32_t{30000});
    }
}
}  // namespace

bool is_connected() { return state && (xEventGroupGetBits(state) & kHasIp); }

esp_err_t start()
{
    if (state) return ESP_ERR_INVALID_STATE;
    const size_t ssid_len = std::strlen(CONFIG_ORANGEBOT_WIFI_SSID);
    const size_t pass_len = std::strlen(CONFIG_ORANGEBOT_WIFI_PASSWORD);
    if (ssid_len == 0 || ssid_len > 32 || pass_len > 64 || (pass_len > 0 && pass_len < 8)) {
        ESP_LOGE(kTag, "invalid Wi-Fi configuration lengths (SSID 1..32, password empty or 8..64)");
        return ESP_ERR_INVALID_ARG;
    }
    if (pass_len == 64 && std::strspn(CONFIG_ORANGEBOT_WIFI_PASSWORD, "0123456789abcdefABCDEF") != 64) {
        ESP_LOGE(kTag, "64-byte WPA PSK must be hexadecimal");
        return ESP_ERR_INVALID_ARG;
    }
    state = xEventGroupCreate();
    if (!state) return ESP_ERR_NO_MEM;
    // Boot-once resources shared for firmware lifetime. Startup errors are fatal.
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    if (!esp_netif_create_default_wifi_sta()) return ESP_ERR_NO_MEM;
    wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_config));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    wifi_config_t config = {};
    std::memcpy(config.sta.ssid, CONFIG_ORANGEBOT_WIFI_SSID, ssid_len);
    std::memcpy(config.sta.password, CONFIG_ORANGEBOT_WIFI_PASSWORD, pass_len);
    config.sta.threshold.authmode = pass_len ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    config.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &config));
    if (xTaskCreate(run, "orange_wifi", 4096, nullptr, 4, &task) != pdPASS) return ESP_ERR_NO_MEM;
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, nullptr, &wifi_handler));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, ESP_EVENT_ANY_ID, on_event, nullptr, &ip_handler));
    return esp_wifi_start();
}
}  // namespace orangebot::wifi_manager
