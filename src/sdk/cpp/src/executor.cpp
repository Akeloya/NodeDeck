#include "nodedeck/executor.hpp"
#include <algorithm>

namespace nodedeck {
Json Limits::wire() const {
    return {{"maxMessageBytes", message_bytes}, {"commandResponseTimeoutMs", 1000}, {"minPollIntervalMs", poll_ms},
        {"operationRetentionMs", retention_ms}, {"deduplicationWindowMs", dedup_ms}, {"deduplicationPersistent", false}};
}
void Limits::validate() const {
    if (message_bytes < initial_message_bytes || !sessions || !commands || !dedup_entries || dedup_bytes < message_bytes + 1024 || !operations ||
        !ping_ms || inactivity_ms <= ping_ms || !session_ms || !poll_ms || !dedup_ms || !retention_ms)
        throw std::invalid_argument("Invalid executor resource limits");
}
Executor::Executor(std::string id, std::string name, std::string secret, Platform platform, Limits limits)
    : id_(std::move(id)), name_(std::move(name)), secret_(std::move(secret)), platform_(std::move(platform)), limits_(limits) {
    limits_.validate();
    if (id_.empty() || id_.size() > 128 || name_.empty() || secret_.empty() || !platform_.now_ms ||
        !platform_.expires_at || !platform_.random_token || !platform_.dispatch)
        throw std::invalid_argument("Gateway identity, secret and platform callbacks are required");
}
void Executor::add(Command c) {
    if (c.id.empty() || c.id.size() > 128 || c.title.empty() || !c.handler || !c.availability)
        throw std::invalid_argument("Invalid command");
    if (commands_.size() >= limits_.commands || commands_.count(c.id)) throw std::invalid_argument("Command capacity or duplicate ID");
    validate_descriptor(c.parameters); validate_descriptor(c.result);
    if (c.parameters["type"] != "object" || c.result["type"] != "object") throw std::invalid_argument("Command root descriptors must be objects");
    const auto key = c.id;
    commands_.emplace(key, std::move(c));
    try {
        if (capabilities().dump().size() + 512 > limits_.message_bytes) throw std::invalid_argument("Catalog exceeds message limit");
    } catch (...) { commands_.erase(key); throw; }
    ++revision_;
}
bool Executor::open(std::uint64_t c) {
    if (sessions_.count(c) || sessions_.size() >= limits_.sessions) return false;
    sessions_.emplace(c, Session{}); return true;
}
void Executor::close(std::uint64_t c) { sessions_.erase(c); }
std::size_t Executor::message_limit(std::uint64_t c) const {
    auto i = sessions_.find(c);
    return i != sessions_.end() && i->second.hello ? limits_.message_bytes : initial_message_bytes;
}
bool Executor::active(const Session& s) const {
    auto now = platform_.now_ms();
    return !s.token.empty() && now < s.expires && now - s.last_pong < limits_.inactivity_ms;
}
bool Executor::authenticated(std::uint64_t c) const {
    auto i = sessions_.find(c); return i != sessions_.end() && active(i->second);
}
std::string Executor::ui_revision() const { return "ui-" + std::to_string(revision_); }
Json Executor::capabilities() const {
    Json commands = Json::array();
    for (const auto& pair : commands_) {
        const auto& c = pair.second;
        auto availability = c.availability();
        if (!availability.is_object() || !availability.contains("enabled") || !availability["enabled"].is_boolean())
            throw ProtocolError("internal_error", "Invalid availability policy result");
        Json def{{"id", c.id}, {"title", c.title}, {"parameters", c.parameters}, {"result", c.result}, {"availability", availability}};
        if (!c.description.empty()) def["description"] = c.description;
        commands.push_back(std::move(def));
    }
    // Revision is opaque; include availability without invalidating the UI revision.
    auto revision = "cap-" + std::to_string(revision_) + "-" + std::to_string(std::hash<std::string>{}(commands.dump()));
    return {{"gateway", {{"id", id_}, {"name", name_}, {"kind", "executor"}}}, {"revision", revision},
        {"features", {"commands", "operations.poll", "ui"}}, {"limits", limits_.wire()},
        {"commands", commands}, {"resources", Json::array()}, {"endpoints", Json::array()}};
}
void Executor::collect() {
    const auto now = platform_.now_ms();
    std::deque<Completion> done;
    { std::lock_guard<std::mutex> lock(mailbox_->mutex); done.swap(mailbox_->completed); }
    for (auto& c : done) {
        auto i = operations_.find(c.token);
        if (i == operations_.end() || !i->second.active) continue;
        i->second.value = std::move(c.value); i->second.active = false;
        i->second.until = now + limits_.retention_ms;
    }
    for (auto i = dedup_.begin(); i != dedup_.end();) {
        auto op = operations_.find(i->second.operation);
        if (now >= i->second.until && (op == operations_.end() || !op->second.active)) i = dedup_.erase(i); else ++i;
    }
    for (auto i = operations_.begin(); i != operations_.end();) {
        if (!i->second.active && now >= i->second.until) i = operations_.erase(i); else ++i;
    }
}
std::optional<Outgoing> Executor::receive(std::uint64_t c, const std::string& bytes) {
    auto connection = sessions_.find(c);
    if (connection == sessions_.end()) throw ProtocolError("unauthorized", "Unknown connection");
    // Malformed or uncorrelatable JSON closes the transport; no invented request ID.
    auto request = parse(bytes, message_limit(c));
    required_string(request, "requestId"); required_string(request, "type");
    auto& s = connection->second;
    collect();
    if (!request.contains("payload") && request["type"] == "session.ping") {
        if (active(s) && !s.ping.empty() && request["requestId"] == s.ping &&
            request.value("protocolVersion", Json()) == "0.1" && !request.contains("error") && !request.contains("accessToken") &&
            request.contains("result") && request["result"].is_object()) {
            s.last_pong = platform_.now_ms(); s.ping.clear();
        }
        return std::nullopt;
    }
    bool close_after = false;
    Json reply;
    try {
        validate_request(request); validate_route(request, id_);
        auto type = request["type"].get<std::string>();
        const auto& p = request["payload"];
        if (type == "protocol.hello") {
            if (s.hello || request.contains("accessToken")) throw ProtocolError("invalid_request", "Invalid hello state");
            if (!p.contains("supportedVersions") || !p["supportedVersions"].is_array() ||
                std::find(p["supportedVersions"].begin(), p["supportedVersions"].end(), "0.1") == p["supportedVersions"].end())
                throw ProtocolError("unsupported_version", "No common protocol version");
            if (!p.contains("client") || !p["client"].is_object()) throw ProtocolError("invalid_request", "client required");
            s.identity.device_id = required_string(p["client"], "id");
            s.identity.device_name = required_string(p["client"], "name", 256);
            reply = response(request, {{"selectedVersion", "0.1"}, {"gatewayId", id_}, {"authMethods", {"sharedSecret"}}, {"maxMessageBytes", limits_.message_bytes}});
            s.hello = true;
        } else if (!s.hello) throw ProtocolError("unauthorized", "hello required");
        else if (type == "auth.login") {
            auto now = platform_.now_ms();
            if (now < s.next_login) {
                reply = failure(request, ProtocolError("rate_limited", "Wait before retrying login", true));
                reply["error"]["retryAfterMs"] = s.next_login - now;
            } else {
                s.next_login = now + 1000;
                if (p.value("method", Json()) != "sharedSecret" || !p.contains("secret") || !p["secret"].is_string() ||
                    !secret_equal(secret_, p["secret"].get<std::string>())) throw ProtocolError("unauthorized", "Invalid credentials");
                auto token = platform_.random_token();
                auto expires = platform_.expires_at(limits_.session_ms);
                for (auto& other : sessions_) if (other.second.identity.device_id == s.identity.device_id) other.second.token.clear();
                s.token = std::move(token); s.expires = now + limits_.session_ms; s.last_pong = s.last_ping = now; s.ping.clear();
                reply = response(request, {{"accessToken", s.token}, {"expiresAt", expires}, {"subjectId", s.identity.subject_id}});
            }
        } else {
            if (!active(s) || !request.contains("accessToken") || !request["accessToken"].is_string() ||
                !secret_equal(s.token, request["accessToken"].get<std::string>())) throw ProtocolError("unauthorized", "Session is not authorized");
            if (type == "auth.logout") {
                s.token.clear(); close_after = true; reply = response(request, {{"revoked", true}});
            } else {
                auto intercepted = interceptor_ ? interceptor_(c, s.identity, request) : std::nullopt;
                reply = intercepted ? *intercepted : response(request, application(s, request));
            }
        }
    } catch (const ProtocolError& e) { reply = failure(request, e); }
      catch (const Json::exception&) { reply = failure(request, ProtocolError("invalid_request", "Invalid payload fields")); }
      catch (const std::exception&) { reply = failure(request, ProtocolError("internal_error", "Request failed")); }
    if (reply.dump().size() > message_limit(c)) reply = failure(request, ProtocolError("message_too_large", "Response exceeds message limit"));
    return Outgoing{std::move(reply), close_after};
}
Json Executor::application(Session& s, const Json& r) {
    const auto type = r["type"].get<std::string>();
    if (type == "capabilities.get") return capabilities();
    if (type == "ui.get") return {{"revision", ui_revision()}, {"capabilitiesRevision", capabilities()["revision"]}, {"screens", Json::array()}};
    if (type == "command.invoke") return invoke(s, r);
    if (type == "operation.get") {
        auto token = required_string(r["payload"], "operationToken", 256);
        auto i = operations_.find(token);
        if (i == operations_.end() || i->second.subject != s.identity.subject_id) throw ProtocolError("operation_not_found", "Operation not found");
        return i->second.value;
    }
    throw ProtocolError("unsupported_type", "Unknown request type");
}
Json Executor::invoke(Session& s, const Json& r) {
    const auto& p = r["payload"];
    const auto id = required_string(p, "commandId", 1024);
    const auto key = Json::array({s.identity.subject_id, s.identity.device_id, r["requestId"]}).dump();
    auto existing = dedup_.find(key);
    if (existing != dedup_.end()) {
        if (existing->second.payload != p) throw ProtocolError("request_conflict", "requestId has different payload");
        return existing->second.reply;
    }
    if (dedup_.size() >= limits_.dedup_entries) throw ProtocolError("rate_limited", "Deduplication capacity exhausted", true);
    std::size_t cached_bytes = 0;
    for (const auto& entry : dedup_) cached_bytes += entry.first.size() + entry.second.payload.dump().size() + entry.second.reply.dump().size();
    if (cached_bytes + key.size() + p.dump().size() + 1024 > limits_.dedup_bytes)
        throw ProtocolError("rate_limited", "Deduplication byte budget exhausted", true);
    Json result;
    std::string token;
    try {
        if (p.contains("uiRevision") && p["uiRevision"] != ui_revision()) throw ProtocolError("schema_outdated", "Refresh catalog and UI");
        auto found = commands_.find(id);
        if (found == commands_.end()) throw ProtocolError("command_not_found", "Unknown command");
        const auto& command = found->second;
        auto availability = command.availability();
        if (!availability.at("enabled").get<bool>()) throw ProtocolError("command_unavailable", availability.value("reason", "Command unavailable"));
        if (!p.contains("arguments")) throw ProtocolError("invalid_arguments", "arguments required");
        validate_value(command.parameters, p["arguments"]);
        if (operations_.size() >= limits_.operations) throw ProtocolError("rate_limited", "Operation capacity exhausted", true);
        token = platform_.random_token();
        Json running{{"operationToken", token}, {"status", "running"}, {"pollAfterMs", limits_.poll_ms}};
        result = {{"status", "accepted"}, {"operationToken", token}, {"pollAfterMs", limits_.poll_ms}};
        // Reserve both records before dispatch, including when a worker completes immediately.
        operations_.emplace(token, Operation{s.identity.subject_id, running});
        dedup_.emplace(key, Cached{p, result, platform_.now_ms() + limits_.dedup_ms, token});
        auto weak = std::weak_ptr<Mailbox>(mailbox_);
        auto handler = command.handler; auto descriptor = command.result; auto args = p["arguments"];
        const auto max_output = limits_.message_bytes - 1024;
        bool scheduled = false;
        try {
            scheduled = platform_.dispatch([weak, handler, descriptor, args, token, max_output] {
                Json completed{{"operationToken", token}};
                try {
                    auto output = handler(args); validate_value(descriptor, output);
                    if (output.dump().size() > max_output) throw ProtocolError("message_too_large", "Command output exceeds message limit");
                    completed["status"] = "completed"; completed["output"] = std::move(output);
                } catch (...) { completed["status"] = "failed"; completed["error"] = error("execution_failed", "Command failed or returned invalid output"); }
                if (auto mailbox = weak.lock()) {
                    std::lock_guard<std::mutex> lock(mailbox->mutex);
                    mailbox->completed.push_back({token, std::move(completed)});
                }
            });
        } catch (...) { scheduled = false; }
        if (!scheduled) {
            operations_.erase(token); dedup_.erase(key);
            throw ProtocolError("rate_limited", "Worker capacity exhausted", true);
        }
        return result;
    } catch (const ProtocolError& e) {
        result = {{"status", "rejected"}, {"error", error(e.code, e.what(), e.retryable)}};
    }
    dedup_.emplace(key, Cached{p, result, platform_.now_ms() + limits_.dedup_ms, {}});
    return result;
}
std::vector<std::pair<std::uint64_t, Outgoing>> Executor::tick() {
    collect();
    std::vector<std::pair<std::uint64_t, Outgoing>> result;
    auto now = platform_.now_ms();
    for (auto& pair : sessions_) {
        auto& s = pair.second;
        if (!active(s)) { s.token.clear(); continue; }
        if (now - s.last_ping < limits_.ping_ms) continue;
        if (s.ping.empty()) s.ping = platform_.random_token();
        s.last_ping = now;
        result.push_back({pair.first, {{{"protocolVersion", "0.1"}, {"requestId", s.ping}, {"type", "session.ping"}, {"payload", Json::object()}}, false}});
    }
    return result;
}
}
