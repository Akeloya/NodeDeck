#pragma once
#include <nlohmann/json.hpp>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace nodedeck {
using Json = nlohmann::json;
constexpr std::size_t initial_message_bytes = 16384;
constexpr std::int64_t max_safe_integer = 9007199254740991LL;
struct ProtocolError : std::runtime_error {
    std::string code;
    bool retryable;
    ProtocolError(std::string code, std::string message, bool retryable = false);
};
Json error(const std::string& code, const std::string& message, bool retryable = false);
Json response(const Json& request, const Json& result);
Json failure(const Json& request, const ProtocolError& e);
Json parse(const std::string& bytes, std::size_t limit);
void validate_request(const Json& request);
void validate_descriptor(const Json& descriptor, unsigned depth = 0);
void validate_value(const Json& descriptor, const Json& value, unsigned depth = 0);
void validate_route(const Json& request, const std::string& gateway_id);
Json forward_route(const Json& request, const std::string& gateway_id);
Json empty_object_descriptor();
std::string required_string(const Json& object, const char* key, std::size_t max_length = 128);
std::size_t unicode_length(const std::string& value);
bool secret_equal(const std::string& a, const std::string& b);

// A byte-stream decoder. feed() may produce several envelopes; UTF-8 decoding
// happens only after the complete frame has arrived. No per-fragment JSON parse.
class Framer {
public:
    explicit Framer(std::size_t limit = initial_message_bytes) : limit_(limit) {}
    void set_limit(std::size_t limit) { limit_ = limit; }
    void feed(const char* bytes, std::size_t length, const std::function<void(std::string)>& emit);
    bool incomplete() const { return !buffer_.empty(); }
private:
    std::size_t limit_;
    std::string buffer_;
};
}
