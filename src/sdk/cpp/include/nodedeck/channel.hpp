#pragma once
#include <optional>
#include <string>
#include <memory>
#include <cstdint>

namespace nodedeck {
class Channel {
public:
    virtual ~Channel() = default;
    virtual void send(const std::string& frame) = 0;
    // nullopt means timeout; EOF and I/O failures throw. Frames exclude LF.
    virtual std::optional<std::string> read(unsigned timeout_ms) = 0;
    virtual void set_limit(std::size_t bytes) = 0;
};
std::unique_ptr<Channel> tcp_connect(const std::string& host, std::uint16_t port, unsigned timeout_ms = 15000);
}
