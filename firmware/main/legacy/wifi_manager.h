#pragma once

#include "esp_err.h"

namespace orangebot::wifi_manager {
// Boot once, owns default STA netif and event handlers for firmware lifetime.
esp_err_t start();
bool is_connected();
}  // namespace orangebot::wifi_manager
