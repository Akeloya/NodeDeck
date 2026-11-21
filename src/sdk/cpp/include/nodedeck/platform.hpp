#pragma once
#include <cstdint>
#include <functional>
#include <string>

namespace nodedeck {
struct Platform {
    // Monotonic milliseconds for TTLs; UTC for the expiresAt wire field.
    std::function<std::uint64_t()> now_ms;
    std::function<std::string(std::uint64_t lifetime_ms)> expires_at;
    // Must use a cryptographic random source, at least 128 bits per token.
    std::function<std::string()> random_token;
    // Enqueue work without waiting for its completion. false means no work started.
    std::function<bool(std::function<void()>)> dispatch;
};
Platform desktop_platform();
#ifdef ESP_PLATFORM
Platform esp32_platform();
#endif
}
