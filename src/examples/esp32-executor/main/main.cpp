#include "nodedeck/tcp.hpp"
#include <esp_event.h>
#include <esp_log.h>
#include <esp_netif.h>
#include <esp_netif_sntp.h>
#include <esp_wifi.h>
#include <nvs_flash.h>
#include <nvs.h>
#include <freertos/FreeRTOS.h>
#include <freertos/event_groups.h>
#include <cstring>

namespace {
EventGroupHandle_t network;
template<std::size_t N>
void read_setting(const char* key, const char* fallback, char (&value)[N]) {
    std::strncpy(value, fallback, N - 1);
    value[N - 1] = '\0';
    nvs_handle_t handle;
    if (nvs_open("nodedeck", NVS_READONLY, &handle) == ESP_OK) {
        std::size_t length = N;
        auto status = nvs_get_str(handle, key, value, &length);
        nvs_close(handle);
        if (status != ESP_OK) {
            std::strncpy(value, fallback, N - 1);
            value[N - 1] = '\0';
        }
    }
}
void network_event(void*, esp_event_base_t base, int32_t event, void*) {
    if (base == WIFI_EVENT && event == WIFI_EVENT_STA_START) esp_wifi_connect();
    if (base == WIFI_EVENT && event == WIFI_EVENT_STA_DISCONNECTED) { xEventGroupClearBits(network, 1); esp_wifi_connect(); }
    if (base == IP_EVENT && event == IP_EVENT_STA_GOT_IP) xEventGroupSetBits(network, 1);
}
}
extern "C" void app_main() {
    // Runtime NVS provisioning also keeps the complete executor linked when CI
    // builds with empty menuconfig credentials. Never compile test secrets in.
    ESP_ERROR_CHECK(nvs_flash_init());
    char secret[129]{}, ssid[33]{}, password[65]{}, gateway_id[129]{};
    read_setting("secret", CONFIG_NODEDECK_SECRET, secret);
    read_setting("ssid", CONFIG_NODEDECK_WIFI_SSID, ssid);
    read_setting("password", CONFIG_NODEDECK_WIFI_PASSWORD, password);
    read_setting("gateway_id", CONFIG_NODEDECK_GATEWAY_ID, gateway_id);
    if (!std::strlen(secret) || !std::strlen(ssid)) {
        ESP_LOGE("nodedeck", "Configure SSID and a nonempty development secret in menuconfig"); return;
    }
    // Do not erase existing NVS automatically: it may contain application data.
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default()); esp_netif_create_default_wifi_sta();
    network = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, network_event, nullptr));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, network_event, nullptr));
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT(); ESP_ERROR_CHECK(esp_wifi_init(&init));
    wifi_config_t wifi{};
    std::strncpy(reinterpret_cast<char*>(wifi.sta.ssid), ssid, sizeof(wifi.sta.ssid));
    std::strncpy(reinterpret_cast<char*>(wifi.sta.password), password, sizeof(wifi.sta.password));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi)); ESP_ERROR_CHECK(esp_wifi_start());
    xEventGroupWaitBits(network, 1, pdFALSE, pdTRUE, portMAX_DELAY);
    esp_sntp_config_t time = ESP_NETIF_SNTP_DEFAULT_CONFIG(CONFIG_NODEDECK_SNTP_SERVER);
    ESP_ERROR_CHECK(esp_netif_sntp_init(&time));
    if (esp_netif_sntp_sync_wait(pdMS_TO_TICKS(30000)) != ESP_OK) {
        ESP_LOGE("nodedeck", "UTC synchronization failed; gateway not started"); return;
    }
    try {
        nodedeck::Limits limits; limits.sessions = 1; limits.operations = 2; limits.dedup_entries = 8;
        nodedeck::Executor gateway(gateway_id, "ESP32 executor", secret, nodedeck::esp32_platform(), limits);
        nodedeck::Command ping; ping.id = "device.ping"; ping.title = "Ping ESP32";
        ping.handler = [](const nodedeck::Json&) { return nodedeck::Json::object(); };
        gateway.add(std::move(ping));
        ESP_LOGI("nodedeck", "Development TCP listening on port 5050");
        nodedeck::serve_tcp(gateway, 5050, "0.0.0.0");
    } catch (const std::exception& e) { ESP_LOGE("nodedeck", "%s", e.what()); }
}
