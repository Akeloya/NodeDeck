#pragma once
#include "channel.hpp"
#include "protocol.hpp"

namespace nodedeck {
// Single-owner client. Host must call poll() while idle to answer heartbeat.
// No automatic reconnect or command replay. A transport error invalidates client.
class Client {
public:
    explicit Client(std::unique_ptr<Channel> channel, unsigned timeout_ms = 15000);
    void login(const std::string& device_id, const std::string& device_name, const std::string& secret,
        const std::string& expected_gateway = {}, const Json& route = Json());
    Json request(Json envelope);
    Json call(const std::string& type, Json payload = Json::object());
    void poll();
    bool connected() const { return channel_ != nullptr; }
private:
    std::unique_ptr<Channel> channel_;
    std::string token_;
    std::string request_prefix_;
    Json route_;
    std::size_t limit_ = initial_message_bytes;
    unsigned timeout_ms_;
    std::uint64_t sequence_ = 0;
    bool ping(const Json& frame);
};
}
