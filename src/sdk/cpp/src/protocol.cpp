#include "nodedeck/protocol.hpp"
#include <algorithm>
#include <cmath>
#include <set>

namespace nodedeck {
ProtocolError::ProtocolError(std::string c, std::string m, bool r)
    : std::runtime_error(std::move(m)), code(std::move(c)), retryable(r) {}
Json error(const std::string& c, const std::string& m, bool r) {
    return {{"code", c}, {"message", m}, {"retryable", r}};
}
Json response(const Json& r, const Json& result) {
    return {{"protocolVersion", "0.1"}, {"requestId", r.at("requestId")}, {"type", r.at("type")}, {"result", result}};
}
Json failure(const Json& r, const ProtocolError& e) {
    auto result = response(r, nullptr);
    result.erase("result");
    result["error"] = error(e.code, e.what(), e.retryable);
    return result;
}
std::size_t unicode_length(const std::string& s) {
    std::size_t n = 0;
    for (unsigned char c : s) if ((c & 0xc0) != 0x80) ++n;
    return n;
}
std::string required_string(const Json& o, const char* key, std::size_t max) {
    if (!o.contains(key) || !o.at(key).is_string())
        throw ProtocolError("invalid_request", std::string(key) + " must be a string");
    auto s = o.at(key).get<std::string>();
    if (s.empty() || s.find_first_not_of(" \t\r\n") == std::string::npos || unicode_length(s) > max)
        throw ProtocolError("invalid_request", std::string(key) + " has invalid length");
    return s;
}
bool secret_equal(const std::string& a, const std::string& b) {
    std::size_t difference = a.size() ^ b.size();
    for (std::size_t i = 0; i < a.size(); ++i)
        difference |= static_cast<unsigned char>(a[i]) ^ (i < b.size() ? static_cast<unsigned char>(b[i]) : 0);
    return difference == 0;
}
Json parse(const std::string& bytes, std::size_t limit) {
    if (bytes.size() > limit) throw ProtocolError("message_too_large", "Message limit exceeded");
    std::vector<std::set<std::string>> keys;
    try {
        auto value = Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json& parsed) {
            if (depth > 32) throw ProtocolError("invalid_request", "JSON nesting limit exceeded");
            if (event == Json::parse_event_t::object_start) keys.emplace_back();
            if (event == Json::parse_event_t::key && !keys.back().insert(parsed.get<std::string>()).second)
                throw ProtocolError("invalid_request", "Duplicate JSON key");
            if (event == Json::parse_event_t::object_end) keys.pop_back();
            return true;
        });
        if (!value.is_object()) throw ProtocolError("invalid_request", "Envelope must be an object");
        return value;
    } catch (const Json::exception&) { throw ProtocolError("invalid_request", "Invalid JSON"); }
}
void validate_request(const Json& r) {
    required_string(r, "requestId");
    if (required_string(r, "protocolVersion") != "0.1") throw ProtocolError("unsupported_version", "Only 0.1 is supported");
    required_string(r, "type");
    if (!r.contains("payload") || !r["payload"].is_object()) throw ProtocolError("invalid_request", "payload must be an object");
}
Json empty_object_descriptor() {
    return {{"type", "object"}, {"properties", Json::object()}, {"required", Json::array()}, {"additionalProperties", false}};
}
void validate_descriptor(const Json& d, unsigned depth) {
    if (depth > 16 || !d.is_object()) throw ProtocolError("invalid_request", "Invalid descriptor nesting");
    const auto type = required_string(d, "type");
    if (type == "object") {
        if (!d.contains("properties") || !d["properties"].is_object() || !d.contains("required") || !d["required"].is_array() ||
            !d.contains("additionalProperties") || d["additionalProperties"] != false)
            throw ProtocolError("invalid_request", "Invalid object descriptor");
        for (const auto& child : d["properties"]) validate_descriptor(child, depth + 1);
        std::set<std::string> names;
        for (const auto& name : d["required"]) {
            if (!name.is_string() || !d["properties"].contains(name.get<std::string>()) || !names.insert(name.get<std::string>()).second)
                throw ProtocolError("invalid_request", "Invalid required property");
        }
    } else if (type == "array") {
        if (!d.contains("items")) throw ProtocolError("invalid_request", "items required");
        validate_descriptor(d["items"], depth + 1);
    } else if (type != "string" && type != "integer" && type != "number" && type != "boolean")
        throw ProtocolError("invalid_request", "Unknown descriptor type");
    for (const char* key : {"minLength", "maxLength", "minItems", "maxItems"})
        if (d.contains(key) && (!d[key].is_number_integer() || d[key].get<double>() < 0))
            throw ProtocolError("invalid_request", "Invalid size constraint");
    for (const char* key : {"minimum", "maximum"})
        if (d.contains(key) && (!d[key].is_number() || !std::isfinite(d[key].get<double>())))
            throw ProtocolError("invalid_request", "Invalid number constraint");
    for (auto pair : {std::pair{"minLength", "maxLength"}, {"minItems", "maxItems"}, {"minimum", "maximum"}})
        if (d.contains(pair.first) && d.contains(pair.second) && d[pair.first].get<double>() > d[pair.second].get<double>())
            throw ProtocolError("invalid_request", "Reversed descriptor bounds");
    if (d.contains("enum")) {
        if (type != "string" || !d["enum"].is_array() || d["enum"].empty()) throw ProtocolError("invalid_request", "Invalid enum");
        for (const auto& v : d["enum"]) if (!v.is_string()) throw ProtocolError("invalid_request", "Enum values must be strings");
    }
}
void validate_value(const Json& d, const Json& v, unsigned depth) {
    auto bad = [] { throw ProtocolError("invalid_arguments", "Value does not match its descriptor"); };
    if (depth > 16 || v.is_null()) bad();
    const auto type = d.at("type").get<std::string>();
    if (type == "object") {
        if (!v.is_object()) bad();
        for (const auto& name : d.at("required")) if (!v.contains(name.get<std::string>())) bad();
        for (auto it = v.begin(); it != v.end(); ++it) {
            if (!d.at("properties").contains(it.key())) bad();
            validate_value(d["properties"][it.key()], it.value(), depth + 1);
        }
    } else if (type == "array") {
        if (!v.is_array()) bad();
        if (d.contains("minItems") && v.size() < d["minItems"].get<std::size_t>()) bad();
        if (d.contains("maxItems") && v.size() > d["maxItems"].get<std::size_t>()) bad();
        for (const auto& item : v) validate_value(d.at("items"), item, depth + 1);
    } else if (type == "string") {
        if (!v.is_string()) bad();
        const auto n = unicode_length(v.get<std::string>());
        if (d.contains("minLength") && n < d["minLength"].get<std::size_t>()) bad();
        if (d.contains("maxLength") && n > d["maxLength"].get<std::size_t>()) bad();
        if (d.contains("enum") && std::find(d["enum"].begin(), d["enum"].end(), v) == d["enum"].end()) bad();
    } else if (type == "boolean") { if (!v.is_boolean()) bad(); }
    else if (type == "integer" || type == "number") {
        if (!v.is_number()) bad();
        double n = v.get<double>();
        if (!std::isfinite(n)) bad();
        if (type == "integer" && (std::floor(n) != n || std::abs(n) > max_safe_integer)) bad();
        if (d.contains("minimum") && n < d["minimum"].get<double>()) bad();
        if (d.contains("maximum") && n > d["maximum"].get<double>()) bad();
    } else bad();
}
void validate_route(const Json& r, const std::string& id) {
    if (!r.contains("route")) return;
    const auto& route = r["route"];
    if (!route.is_object() || !route.contains("visitedGatewayIds") || !route["visitedGatewayIds"].is_array() ||
        !route.contains("remainingHops") || !route["remainingHops"].is_number_integer())
        throw ProtocolError("invalid_request", "Invalid route");
    auto raw_hops = route["remainingHops"].get<double>();
    if (raw_hops < 0 || raw_hops > 16) throw ProtocolError("invalid_request", "Invalid hop budget");
    auto hops = static_cast<int>(raw_hops);
    if (hops < 0 || hops > 16 || route["visitedGatewayIds"].size() > static_cast<std::size_t>(16 - hops)) throw ProtocolError("invalid_request", "Invalid hop budget");
    std::set<std::string> visited;
    for (const auto& v : route["visitedGatewayIds"]) {
        if (!v.is_string() || v.get<std::string>().empty() || unicode_length(v.get<std::string>()) > 128) throw ProtocolError("invalid_request", "Invalid visited gateway");
        if (v == id || !visited.insert(v.get<std::string>()).second) throw ProtocolError("route_loop", "Route contains a cycle");
    }
}
Json forward_route(const Json& r, const std::string& id) {
    validate_route(r, id);
    Json route = r.value("route", Json{{"visitedGatewayIds", Json::array()}, {"remainingHops", 16}});
    if (route["remainingHops"].get<int>() == 0) throw ProtocolError("route_hop_limit", "Hop budget exhausted");
    route["remainingHops"] = route["remainingHops"].get<int>() - 1;
    route["visitedGatewayIds"].push_back(id);
    return route;
}
void Framer::feed(const char* bytes, std::size_t count, const std::function<void(std::string)>& emit) {
    for (std::size_t i = 0; i < count; ++i) {
        if (bytes[i] == '\n') {
            if (!buffer_.empty() && buffer_.back() == '\r') buffer_.pop_back();
            if (buffer_.empty()) throw ProtocolError("invalid_request", "Empty frame");
            auto frame = std::move(buffer_); buffer_.clear(); emit(std::move(frame));
        } else {
            if (buffer_.size() >= limit_) throw ProtocolError("message_too_large", "Frame limit exceeded");
            buffer_.push_back(bytes[i]);
        }
    }
}
}
