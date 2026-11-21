#include "nodedeck/executor.hpp"
#ifdef NODEDECK_FULL
#include "nodedeck/node.hpp"
#endif
#include <iostream>
#include <deque>

using namespace nodedeck;
namespace {
int checks = 0;
void check(bool ok, const char* message) { ++checks; if (!ok) throw std::runtime_error(message); }
template<class F> void rejects(F f, const std::string& code) {
    try { f(); } catch (const ProtocolError& e) { check(e.code == code, "Wrong error code"); return; }
    throw std::runtime_error("Expected rejection");
}
struct Runtime {
    std::uint64_t now = 0, sequence = 0;
    std::deque<std::function<void()>> jobs;
    Platform platform() {
        return {[this] { return now; }, [](auto) { return "2030-01-01T00:00:00Z"; },
            [this] { return "token-" + std::to_string(++sequence); },
            [this](auto work) { jobs.push_back(std::move(work)); return true; }};
    }
    void complete() { while (!jobs.empty()) { auto job = std::move(jobs.front()); jobs.pop_front(); job(); } }
};
Json request(std::string type, Json payload = Json::object(), std::string id = "r1", std::string token = {}) {
    Json r{{"protocolVersion", "0.1"}, {"requestId", id}, {"type", type}, {"payload", payload}};
    if (!token.empty()) r["accessToken"] = token;
    return r;
}
Json exchange(Gateway& gateway, std::uint64_t c, const Json& r) {
    auto out = gateway.receive(c, r.dump()); check(out.has_value(), "Response missing"); return out->message;
}
std::string login(Gateway& gateway, std::uint64_t c, const std::string& device = "test") {
    check(gateway.open(c), "Open failed");
    auto hello = exchange(gateway, c, request("protocol.hello", {{"supportedVersions", {"0.1"}}, {"client", {{"id", device}, {"name", "Test"}}}}));
    check(hello["result"]["maxMessageBytes"] == 16384, "Embedded hello limit");
    auto auth = exchange(gateway, c, request("auth.login", {{"method", "sharedSecret"}, {"secret", "secret"}}));
    return auth["result"]["accessToken"].get<std::string>();
}
Command echo(int& calls) {
    Command c; c.id = "echo"; c.title = "Echo";
    c.parameters["properties"] = {{"text", {{"type", "string"}, {"maxLength", 8}}}};
    c.parameters["required"] = {"text"}; c.result = c.parameters;
    c.handler = [&calls](const Json& args) { ++calls; return args; }; return c;
}
void framing_and_validation() {
    Framer f; std::vector<std::string> out;
    const std::string wire = "{\"text\":\"Привет😀\"}\n{\"b\":true}\r\n";
    for (char c : wire) f.feed(&c, 1, [&](auto frame) { out.push_back(frame); });
    check(out.size() == 2 && parse(out[0], 16384)["text"] == "Привет😀", "Fragmented UTF-8");
    check(!f.incomplete(), "Frame remainder");
    rejects([] { parse("{\"a\":{\"x\":1,\"x\":2}}", 16384); }, "invalid_request");
    rejects([] { parse("{\"x\":1e400}", 16384); }, "invalid_request");
    rejects([] { Framer f(2); f.feed("abc", 3, [](auto) {}); }, "message_too_large");
    rejects([] { Framer f; f.feed("\n", 1, [](auto) {}); }, "invalid_request");
    validate_value({{"type", "string"}, {"maxLength", 1}}, "😀");
    rejects([] { validate_value({{"type", "integer"}}, 9007199254740992LL); }, "invalid_arguments");
    rejects([] { validate_value({{"type", "integer"}}, "1"); }, "invalid_arguments");
    rejects([] { validate_value(empty_object_descriptor(), {{"extra", true}}); }, "invalid_arguments");
    auto r = request("capabilities.get"); r["route"] = {{"visitedGatewayIds", {"g"}}, {"remainingHops", 15}};
    rejects([&] { validate_route(r, "g"); }, "route_loop");
}
void executor_lifecycle() {
    Runtime rt; Limits limits; limits.sessions = 3; limits.dedup_entries = 2; limits.operations = 2;
    limits.ping_ms = 10; limits.inactivity_ms = 50; limits.dedup_ms = 100; limits.retention_ms = 100;
    Executor g("g", "Gateway", "secret", rt.platform(), limits); int calls = 0; g.add(echo(calls));
    check(g.open(9), "Open unauthorized");
    check(exchange(g, 9, request("capabilities.get"))["error"]["code"] == "unauthorized", "Pre-hello auth"); g.close(9);
    auto token = login(g, 1);
    auto payload = Json{{"commandId", "echo"}, {"arguments", {{"text", "hi"}}}};
    auto invoke = request("command.invoke", payload, "invoke", token);
    auto accepted = exchange(g, 1, invoke);
    check(accepted["result"]["status"] == "accepted" && calls == 0, "Reserve before work");
    check(exchange(g, 1, invoke) == accepted && rt.jobs.size() == 1, "Dedup pending");
    auto changed = invoke; changed["payload"]["arguments"]["text"] = "changed";
    check(exchange(g, 1, changed)["error"]["code"] == "request_conflict", "Payload conflict");
    auto operation = accepted["result"]["operationToken"];
    check(exchange(g, 1, request("operation.get", {{"operationToken", operation}}, "poll", token))["result"]["status"] == "running", "Running operation");
    rt.now = 10; auto ping = g.tick(); check(ping.size() == 1, "Ping while handler pending");
    check(!g.receive(1, response(ping[0].second.message, Json::object()).dump()), "Pong has no response");
    rt.complete(); g.tick(); check(calls == 1, "Executed once");
    auto done = exchange(g, 1, request("operation.get", {{"operationToken", operation}}, "poll", token));
    check(done["result"]["status"] == "completed" && done["result"]["output"]["text"] == "hi", "Operation output");
    g.close(1); token = login(g, 2); invoke["accessToken"] = token;
    check(exchange(g, 2, invoke)["result"] == accepted["result"] && calls == 1, "Dedup across reconnect");
    auto second = invoke; second["requestId"] = "second"; exchange(g, 2, second);
    auto third = invoke; third["requestId"] = "third";
    check(exchange(g, 2, third)["error"]["code"] == "rate_limited", "Bounded dedup");
    auto replacement = login(g, 3);
    check(exchange(g, 2, request("capabilities.get", Json::object(), "r", token))["error"]["code"] == "unauthorized", "Device session replacement");
    rt.now = 70; g.tick();
    check(exchange(g, 3, request("capabilities.get", Json::object(), "r", replacement))["error"]["code"] == "unauthorized", "Heartbeat timeout");
    rt.complete(); rt.now = 300; g.tick(); g.close(2); g.close(3);
    auto fresh = login(g, 4); invoke["accessToken"] = fresh;
    check(exchange(g, 4, invoke)["result"]["status"] == "accepted", "Expired cache reclaimed");
    rt.complete(); check(calls == 3, "New execution after TTL");
    auto logout = g.receive(4, request("auth.logout", Json::object(), "bye", fresh).dump());
    check(logout->close && logout->message["result"]["revoked"] == true, "Logout closes transport");
}
void rejection_and_retention() {
    Runtime rt; Limits limits; limits.operations = 1; limits.dedup_entries = 8; limits.dedup_ms = 10;
    Executor g("g", "Gateway", "secret", rt.platform(), limits); int calls = 0; auto c = echo(calls);
    bool enabled = false; c.availability = [&] { return Json{{"enabled", enabled}, {"reason", "Offline"}}; }; g.add(std::move(c));
    auto token = login(g, 1);
    auto invoke = request("command.invoke", {{"commandId", "echo"}, {"arguments", {{"text", "ok"}}}}, "a", token);
    auto catalog = g.capabilities();
    check(exchange(g, 1, invoke)["result"]["error"]["code"] == "command_unavailable", "Availability enforced");
    enabled = true; check(catalog["revision"] != g.capabilities()["revision"], "Availability revision");
    check(exchange(g, 1, invoke)["result"]["status"] == "rejected", "Rejected retry remains cached");
    invoke["requestId"] = "b"; exchange(g, 1, invoke);
    rt.now = 20; g.tick();
    check(exchange(g, 1, invoke)["result"]["status"] == "accepted" && rt.jobs.size() == 1, "Active operation retained past dedup TTL");
    invoke["requestId"] = "c";
    check(exchange(g, 1, invoke)["result"]["error"]["code"] == "rate_limited", "Operation bound");
    rt.complete(); g.tick();
    auto wrong = request("command.invoke", {{"commandId", "echo"}, {"arguments", {{"text", 7}}}}, "bad", token);
    check(exchange(g, 1, wrong)["result"]["error"]["code"] == "invalid_arguments", "Strict input typing");
}
#ifdef NODEDECK_FULL
class Loopback final : public Channel {
    Gateway& gateway_; std::uint64_t id_; std::deque<std::string> frames_;
public:
    Loopback(Gateway& g, std::uint64_t id) : gateway_(g), id_(id) { if (!g.open(id)) throw std::runtime_error("Open failed"); }
    ~Loopback() override { gateway_.close(id_); }
    void send(const std::string& frame) override { auto reply = gateway_.receive(id_, frame); if (reply) frames_.push_back(reply->message.dump()); }
    std::optional<std::string> read(unsigned) override {
        for (auto& out : gateway_.tick()) if (out.first == id_) frames_.push_back(out.second.message.dump());
        if (frames_.empty()) return std::nullopt;
        auto frame = frames_.front(); frames_.pop_front(); return frame;
    }
    void set_limit(std::size_t) override {}
};
void routing() {
    Runtime rt; Limits limits; limits.sessions = 8;
    Executor downstream("peer", "Peer", "secret", rt.platform(), limits); int calls = 0; downstream.add(echo(calls));
    Node node("node", "Node", "secret", rt.platform(), limits); std::uint64_t next = 0;
    node.add_peer({"peer", "Peer", "secret", "Description", [&] { return std::make_unique<Loopback>(downstream, ++next); }});
    Client client(std::make_unique<Loopback>(node, 1)); client.login("phone", "Phone", "secret", "node");
    auto catalog = client.call("capabilities.get"); check(catalog["gateway"]["kind"] == "node", "Node directory");
    auto id = catalog["commands"][0]["id"];
    auto select = client.call("command.invoke", {{"commandId", id}, {"arguments", Json::object()}});
    check(select["refreshCapabilities"] == true, "Select refresh");
    auto peer = client.call("capabilities.get"); check(peer["gateway"]["id"] == "peer" && peer["commands"].size() == 2, "Routed catalog with return command");
    auto accepted = client.call("command.invoke", {{"commandId", "echo"}, {"arguments", {{"text", "route"}}}});
    rt.complete();
    auto done = client.call("operation.get", {{"operationToken", accepted["operationToken"]}});
    check(done["status"] == "completed" && calls == 1, "Routed command and operation");
    client.call("command.invoke", {{"commandId", peer["commands"][1]["id"]}, {"arguments", Json::object()}});
    check(client.call("capabilities.get")["gateway"]["id"] == "node", "Return to directory");
    Client bad(std::make_unique<Loopback>(downstream, ++next));
    rejects([&] { bad.login("other", "Other", "secret", "wrong"); }, "invalid_response");
    // A new client instance with the same persisted device ID must not restart
    // request IDs and accidentally reuse an earlier invocation's dedup key.
    for (const auto* text : {"first", "second"}) {
        Client reconnect(std::make_unique<Loopback>(downstream, ++next));
        reconnect.login("persistent-device", "Device", "secret", "peer");
        auto result = reconnect.call("command.invoke", {{"commandId", "echo"}, {"arguments", {{"text", text}}}});
        check(result["status"] == "accepted", "Fresh request IDs across client instances");
        rt.complete();
    }
    check(calls == 3, "Reconnect must not replay a cached invocation");
}
#endif
}
int main() {
    try {
        framing_and_validation(); executor_lifecycle(); rejection_and_retention();
#ifdef NODEDECK_FULL
        routing();
#endif
        std::cout << checks << " checks passed\n";
    } catch (const std::exception& e) { std::cerr << "FAILED after " << checks << " checks: " << e.what() << '\n'; return 1; }
}
