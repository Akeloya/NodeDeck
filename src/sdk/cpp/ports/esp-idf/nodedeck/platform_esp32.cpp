#include "nodedeck/platform.hpp"
#include <esp_timer.h>
#include <esp_random.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <ctime>
#include <memory>
#include <stdexcept>

namespace nodedeck {
Platform esp32_platform() {
    Platform p;
    p.now_ms = [] { return static_cast<std::uint64_t>(esp_timer_get_time() / 1000); };
    p.expires_at = [](std::uint64_t lifetime) {
        auto now = std::time(nullptr);
        if (now < 1700000000) throw std::runtime_error("Set UTC clock before accepting authenticated sessions");
        auto expiry = now + static_cast<std::time_t>(lifetime / 1000);
        std::tm utc{}; gmtime_r(&expiry, &utc); char text[32];
        std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &utc); return std::string(text);
    };
    p.random_token = [] {
        // Wi-Fi must be running (as in the example) to supply continuous entropy.
        unsigned char bytes[32]; esp_fill_random(bytes, sizeof(bytes));
        const char* hex = "0123456789abcdef"; std::string token;
        for (auto b : bytes) { token += hex[b >> 4]; token += hex[b & 15]; } return token;
    };
    p.dispatch = [](std::function<void()> work) {
        auto job = std::make_unique<std::function<void()>>(std::move(work));
        auto status = xTaskCreate([](void* arg) {
            {
                std::unique_ptr<std::function<void()>> fn(static_cast<std::function<void()>*>(arg));
                (*fn)();
            }
            vTaskDelete(nullptr);
        }, "nodedeck-command", 8192, job.get(), 4, nullptr);
        if (status != pdPASS) return false;
        job.release(); return true;
    };
    return p;
}
}
