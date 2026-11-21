#include "nodedeck/platform.hpp"
#include <chrono>
#include <ctime>
#include <stdexcept>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#else
#include <sys/random.h>
#include <cerrno>
#endif

namespace nodedeck {
Platform desktop_platform() {
    Platform p;
    p.now_ms = [] { return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); };
    p.expires_at = [](std::uint64_t ms) {
        auto time = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now() + std::chrono::milliseconds(ms));
        std::tm utc{};
#ifdef _WIN32
        gmtime_s(&utc, &time);
#else
        gmtime_r(&time, &utc);
#endif
        char text[32]; std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &utc); return std::string(text);
    };
    p.random_token = [] {
        unsigned char bytes[32];
#ifdef _WIN32
        if (BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
            throw std::runtime_error("System random source failed");
#else
        std::size_t offset = 0;
        while (offset < sizeof(bytes)) {
            auto count = getrandom(bytes + offset, sizeof(bytes) - offset, 0);
            if (count < 0 && errno == EINTR) continue;
            if (count <= 0) throw std::runtime_error("System random source failed");
            offset += static_cast<std::size_t>(count);
        }
#endif
        const char* hex = "0123456789abcdef"; std::string token;
        for (auto b : bytes) { token += hex[b >> 4]; token += hex[b & 15]; }
        return token;
    };
    p.dispatch = [](std::function<void()> work) {
        try { std::thread(std::move(work)).detach(); return true; } catch (...) { return false; }
    };
    return p;
}
}
