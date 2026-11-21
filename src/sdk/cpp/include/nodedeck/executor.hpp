#pragma once
#include "platform.hpp"
#include "protocol.hpp"
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <deque>

namespace nodedeck {
struct Limits {
    std::size_t message_bytes = 16384;
    std::size_t sessions = 2;
    std::size_t commands = 16;
    std::size_t dedup_entries = 32;
    std::size_t dedup_bytes = 65536;
    std::size_t operations = 8;
    std::uint64_t dedup_ms = 60000;
    std::uint64_t retention_ms = 60000;
    std::uint64_t ping_ms = 60000;
    std::uint64_t inactivity_ms = 300000;
    std::uint64_t session_ms = 43200000;
    unsigned poll_ms = 250;
    Json wire() const;
    void validate() const;
};
struct Command {
    std::string id, title;
    Json parameters = empty_object_descriptor();
    Json result = empty_object_descriptor();
    std::function<Json(const Json&)> handler;
    std::function<Json()> availability = [] { return Json{{"enabled", true}}; };
    std::string description;
};
struct Identity { std::string device_id, device_name, subject_id = "operator"; };
struct Outgoing { Json message; bool close = false; };

class Gateway {
public:
    virtual ~Gateway() = default;
    virtual bool open(std::uint64_t connection) = 0;
    virtual void close(std::uint64_t connection) = 0;
    virtual std::optional<Outgoing> receive(std::uint64_t connection, const std::string& bytes) = 0;
    virtual std::vector<std::pair<std::uint64_t, Outgoing>> tick() = 0;
    virtual std::size_t message_limit(std::uint64_t connection) const = 0;
};

// All methods are owned by ONE event loop. Command handlers run through dispatch;
// completions cross back via a bounded mailbox. Never call receive from a worker.
class Executor : public Gateway {
public:
    Executor(std::string id, std::string name, std::string secret, Platform platform, Limits limits = {});
    void add(Command command);
    bool open(std::uint64_t connection) override;
    void close(std::uint64_t connection) override;
    std::optional<Outgoing> receive(std::uint64_t connection, const std::string& bytes) override;
    std::vector<std::pair<std::uint64_t, Outgoing>> tick() override;
    std::size_t message_limit(std::uint64_t connection) const override;
    const std::string& id() const { return id_; }
    // Application interceptor runs only after authentication, for application types.
    // Return a complete envelope or nullopt to execute locally.
    using Interceptor = std::function<std::optional<Json>(std::uint64_t, const Identity&, const Json&)>;
    void intercept(Interceptor interceptor) { interceptor_ = std::move(interceptor); }
    bool authenticated(std::uint64_t connection) const;
    Json capabilities() const;
private:
    struct Session {
        bool hello = false;
        Identity identity;
        std::string token, ping;
        std::uint64_t expires = 0, last_pong = 0, last_ping = 0, next_login = 0;
    };
    struct Cached { Json payload, reply; std::uint64_t until; std::string operation; };
    struct Operation { std::string subject; Json value; std::uint64_t until = 0; bool active = true; };
    struct Completion { std::string token; Json value; };
    struct Mailbox { std::mutex mutex; std::deque<Completion> completed; };
    std::string id_, name_, secret_;
    Platform platform_;
    Limits limits_;
    std::uint64_t revision_ = 1;
    std::map<std::uint64_t, Session> sessions_;
    std::map<std::string, Command> commands_;
    std::map<std::string, Cached> dedup_;
    std::map<std::string, Operation> operations_;
    std::shared_ptr<Mailbox> mailbox_ = std::make_shared<Mailbox>();
    Interceptor interceptor_;
    void collect();
    bool active(const Session& session) const;
    Json application(Session& session, const Json& request);
    Json invoke(Session& session, const Json& request);
    std::string ui_revision() const;
};
}
