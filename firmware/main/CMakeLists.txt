idf_component_register(
    SRCS "app.cpp" "board_audio.cpp" "legacy/capture.cpp" "legacy/wifi_manager.cpp"
    INCLUDE_DIRS "." "legacy"
    REQUIRES micro_ros_espidf_component nvs_flash esp_wifi esp_event esp_netif
             esp_timer esp_driver_i2s esp_driver_gpio esp_psram esp_hw_support
             esp_system heap lwip
)
