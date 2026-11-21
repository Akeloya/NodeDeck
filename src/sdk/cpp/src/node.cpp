#include "nodedeck/node.hpp"

namespace nodedeck { namespace {
std::string hex(const std::string& text) {
    const char* alphabet = "0123456789ABCDEF"; std::string out;
    for (unsigned char c : text) { out += alphabet[c >> 4]; out += alphabet[c & 15]; } return out;
}
Json navigation_command(const std::string& id, const std::string& title, const std::string& description) {
    auto result = empty_object_descriptor();
    result["properties"] = {{"gatewayId", {{"type", "string"}}}, {"connected", {{"type", "boolean"}}}};
    result["required"] = {"gatewayId", "connected"};
    return {{"id", id}, {"title", title}, {"description", description}, {"parameters", empty_object_descriptor()},
        {"result", result}, {"availability", {{"enabled", true}}}};
}
}
Node::Node(std::string id, std::string name, std::string secret, Platform p, Limits limits)
    : executor_(std::move(id), std::move(name), std::move(secret), p, limits), platform_(std::move(p)), limits_(limits) {
    executor_.intercept([this](auto c, const auto& identity, const auto& request) { return handle(c, identity, request); });
}
std::string Node::disconnect_id() const { return "gateway.disconnect." + hex(executor_.id()); }
std::string Node::connect_id(const std::string& peer) const { return "gateway.connect." + hex(executor_.id()) + "." + hex(peer); }
void Node::add_peer(Peer peer) {
    if (peer.id.empty() || peer.id.size() > 128 || peer.id == executor_.id() || peers_.count(peer.id) ||
        !peer.connect || peer.secret.empty() || peers_.size() >= limits_.commands) throw std::invalid_argument("Invalid/duplicate peer");
    auto id = peer.id; peers_.emplace(id, std::move(peer));
    if (directory().dump().size() + 512 > limits_.message_bytes) { peers_.erase(id); throw std::invalid_argument("Directory exceeds message limit"); }
}
Json Node::directory() const {
    auto catalog = executor_.capabilities(); catalog["gateway"]["kind"] = "node";
    for (const auto& p : peers_) catalog["commands"].push_back(navigation_command(connect_id(p.first), p.second.name, p.second.description));
    catalog["revision"] = "node-" + std::to_string(std::hash<std::string>{}(catalog["commands"].dump()));
    return catalog;
}
void Node::close(std::uint64_t c) { selected_.erase(c); executor_.close(c); }
std::optional<Outgoing> Node::receive(std::uint64_t c, const std::string& bytes) {
    auto reply = executor_.receive(c, bytes);
    for (auto i = selected_.begin(); i != selected_.end();) {
        if (!executor_.authenticated(i->first)) i = selected_.erase(i); else ++i;
    }
    return reply;
}
std::optional<Json> Node::handle(std::uint64_t c, const Identity& who, const Json& r) {
    auto type = r["type"].get<std::string>();
    auto selection = selected_.find(c);
    if (type == "command.invoke") {
        const auto& p = r["payload"];
        auto command = required_string(p, "commandId", 1024);
        const Peer* target = nullptr;
        for (const auto& peer : peers_) if (command == connect_id(peer.first)) target = &peer.second;
        if (target || command == disconnect_id()) {
            auto key = Json::array({who.subject_id, who.device_id, r["requestId"]}).dump();
            auto old = navigation_.find(key);
            if (old != navigation_.end()) {
                if (old->second.payload != p) throw ProtocolError("request_conflict", "Navigation request ID conflict");
                return old->second.reply;
            }
            if (navigation_.size() >= limits_.dedup_entries) throw ProtocolError("rate_limited", "Navigation cache is full", true);
            Json reply;
            try {
                if (target && selection == selected_.end() && p.contains("uiRevision") && p["uiRevision"] != directory()["revision"])
                    throw ProtocolError("schema_outdated", "Refresh the node directory");
                if (!p.contains("arguments") || p["arguments"] != Json::object()) throw ProtocolError("invalid_arguments", "Navigation takes no arguments");
                if (target) {
                    auto route = forward_route(r, executor_.id());
                    if (std::find(route["visitedGatewayIds"].begin(), route["visitedGatewayIds"].end(), target->id) != route["visitedGatewayIds"].end())
                        throw ProtocolError("route_loop", "Cannot route backwards");
                    auto client = std::make_unique<Client>(target->connect());
                    client->login(who.device_id, who.device_name, target->secret, target->id, route);
                    selected_[c] = Selected{target->id, std::move(client)};
                } else selected_.erase(c);
                reply = response(r, {{"status", "completed"}, {"output", {{"gatewayId", target ? target->id : executor_.id()}, {"connected", target != nullptr}}}, {"refreshCapabilities", true}});
            } catch (const ProtocolError& e) { reply = response(r, {{"status", "rejected"}, {"error", error(e.code, e.what())}}); }
              catch (...) { reply = response(r, {{"status", "rejected"}, {"error", error("gateway_unavailable", "Peer connection failed")}}); }
            navigation_.emplace(key, Navigation{p, reply, platform_.now_ms() + limits_.dedup_ms});
            return reply;
        }
    }
    if (selection != selected_.end()) {
        try {
            auto forwarded = r; forwarded["route"] = forward_route(r, executor_.id());
            auto& visited = forwarded["route"]["visitedGatewayIds"];
            if (std::find(visited.begin(), visited.end(), selection->second.peer) != visited.end()) throw ProtocolError("route_loop", "Cannot route backwards");
            auto reply = selection->second.client->request(forwarded);
            if (type == "capabilities.get" && reply.contains("result")) {
                reply["result"]["commands"].push_back(navigation_command(disconnect_id(), "Return to " + executor_.id(), "Return to gateway directory"));
                // The outer transport's limit still applies to routed envelopes.
                reply["result"]["limits"]["maxMessageBytes"] = limits_.message_bytes;
            }
            return reply;
        } catch (const ProtocolError&) {
            if (selection->second.client->connected()) throw;
            selected_.erase(c);
            if (type == "command.invoke") return response(r, {{"status", "failed"}, {"error", error("gateway_unavailable", "Peer disconnected; outcome may be unknown")}, {"refreshCapabilities", true}});
            throw ProtocolError("gateway_unavailable", "Peer disconnected");
        } catch (...) {
            selected_.erase(c);
            if (type == "command.invoke") return response(r, {{"status", "failed"}, {"error", error("gateway_unavailable", "Peer disconnected; outcome may be unknown")}, {"refreshCapabilities", true}});
            throw ProtocolError("gateway_unavailable", "Peer disconnected");
        }
    }
    if (type == "capabilities.get") return response(r, directory());
    if (type == "ui.get") return response(r, {{"revision", directory()["revision"]}, {"capabilitiesRevision", directory()["revision"]}, {"screens", Json::array()}});
    return std::nullopt;
}
std::vector<std::pair<std::uint64_t, Outgoing>> Node::tick() {
    auto result = executor_.tick();
    for (auto i = selected_.begin(); i != selected_.end();) {
        if (!executor_.authenticated(i->first)) { i = selected_.erase(i); continue; }
        // Preserve failed selection until a request reports route failure; never
        // silently reinterpret a downstream command as a local command.
        try { i->second.client->poll(); } catch (...) { }
        ++i;
    }
    for (auto i = navigation_.begin(); i != navigation_.end();) {
        if (platform_.now_ms() >= i->second.until) i = navigation_.erase(i); else ++i;
    }
    return result;
}
}
