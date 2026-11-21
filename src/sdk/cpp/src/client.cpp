#include "nodedeck/client.hpp"
#include <chrono>
#include <random>

namespace nodedeck {
Client::Client(std::unique_ptr<Channel> channel, unsigned timeout) : channel_(std::move(channel)), timeout_ms_(timeout) {
    if (!channel_ || !timeout) throw std::invalid_argument("Channel and timeout required");
    std::random_device random;
    for (int i = 0; i < 4; ++i) request_prefix_ += std::to_string(random()) + "-";
}
bool Client::ping(const Json& frame) {
    if (!frame.contains("payload")) return false;
    validate_request(frame);
    if (frame["type"] != "session.ping" || frame.contains("accessToken")) throw ProtocolError("invalid_response", "Unexpected gateway request");
    channel_->send(response(frame, Json::object()).dump()); return true;
}
Json Client::request(Json r) {
    if (!channel_) throw std::runtime_error("Client disconnected");
    validate_request(r);
    r.erase("accessToken");
    if (r["type"] != "protocol.hello" && r["type"] != "auth.login") r["accessToken"] = token_;
    if (!route_.is_null() && !r.contains("route")) r["route"] = route_;
    try {
        if (r.dump().size() > limit_) throw ProtocolError("message_too_large", "Request too large");
        channel_->send(r.dump());
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms_);
        while (true) {
            auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
            if (remaining <= 0) throw std::runtime_error("Request timed out; outcome may be unknown");
            auto bytes = channel_->read(static_cast<unsigned>(remaining));
            if (!bytes) throw std::runtime_error("Request timed out; outcome may be unknown");
            auto reply = parse(*bytes, limit_);
            if (ping(reply)) continue;
            if (reply.value("requestId", Json()) != r["requestId"] || reply.value("type", Json()) != r["type"] ||
                reply.value("protocolVersion", Json()) != "0.1" || reply.contains("result") == reply.contains("error"))
                throw ProtocolError("invalid_response", "Response correlation or envelope is invalid");
            return reply;
        }
    } catch (...) { channel_.reset(); throw; }
}
Json Client::call(const std::string& type, Json payload) {
    auto reply = request({{"protocolVersion", "0.1"}, {"requestId", request_prefix_ + std::to_string(++sequence_)}, {"type", type}, {"payload", payload}});
    if (reply.contains("error")) throw ProtocolError(reply["error"].value("code", "invalid_response"), reply["error"].value("message", "Gateway error"));
    return reply["result"];
}
void Client::login(const std::string& id, const std::string& name, const std::string& secret, const std::string& expected, const Json& route) {
    route_ = route;
    try {
        auto hello = call("protocol.hello", {{"supportedVersions", {"0.1"}}, {"client", {{"id", id}, {"name", name}}}});
        if (hello.at("selectedVersion") != "0.1" || (!expected.empty() && hello.at("gatewayId") != expected))
            throw ProtocolError("invalid_response", "Unexpected gateway identity/version");
        if (!hello.at("maxMessageBytes").is_number_unsigned() && !hello.at("maxMessageBytes").is_number_integer())
            throw ProtocolError("invalid_response", "Invalid message limit");
        auto bytes = hello.at("maxMessageBytes").get<std::int64_t>();
        if (bytes < static_cast<std::int64_t>(initial_message_bytes) || bytes > 16 * 1024 * 1024)
            throw ProtocolError("invalid_response", "Unsupported peer message limit");
        limit_ = static_cast<std::size_t>(bytes); channel_->set_limit(limit_);
        auto auth = call("auth.login", {{"method", "sharedSecret"}, {"secret", secret}});
        token_ = required_string(auth, "accessToken", 4096);
    } catch (...) { channel_.reset(); throw; }
}
void Client::poll() {
    if (!channel_) return;
    try {
        // Bounded work per event-loop iteration.
        for (int i = 0; i < 4; ++i) {
            auto bytes = channel_->read(0); if (!bytes) return;
            if (!ping(parse(*bytes, limit_))) throw ProtocolError("invalid_response", "Unsolicited response");
        }
    } catch (...) { channel_.reset(); throw; }
}
}
