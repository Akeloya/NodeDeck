#pragma once
#include "executor.hpp"
#include "channel.hpp"

namespace nodedeck {
// Explicit development transport: no TLS. Bind to loopback by default.
// The host owns network setup (ESP-IDF Wi-Fi/Ethernet, Linux interfaces).
void serve_tcp(Gateway& gateway, std::uint16_t port, const std::string& bind_address = "127.0.0.1",
    const std::function<bool()>& stop = [] { return false; });
}
