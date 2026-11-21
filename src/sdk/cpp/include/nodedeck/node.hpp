#pragma once
#include "client.hpp"
#include "executor.hpp"

namespace nodedeck {
struct Peer {
    std::string id, name, secret, description;
    std::function<std::unique_ptr<Channel>()> connect;
};
// Desktop-only target. Each upstream connection owns its own downstream client.
// TCP transport is injected; the node never retries or fails over commands.
class Node : public Gateway {
public:
    Node(std::string id, std::string name, std::string secret, Platform platform, Limits limits = {});
    void add_peer(Peer peer);
    bool open(std::uint64_t c) override { return executor_.open(c); }
    void close(std::uint64_t c) override;
    std::optional<Outgoing> receive(std::uint64_t c, const std::string& bytes) override;
    std::vector<std::pair<std::uint64_t, Outgoing>> tick() override;
    std::size_t message_limit(std::uint64_t c) const override { return executor_.message_limit(c); }
private:
    struct Selected { std::string peer; std::unique_ptr<Client> client; };
    Executor executor_;
    Platform platform_;
    Limits limits_;
    std::map<std::string, Peer> peers_;
    std::map<std::uint64_t, Selected> selected_;
    struct Navigation { Json payload, reply; std::uint64_t until; };
    std::map<std::string, Navigation> navigation_;
    std::string disconnect_id() const;
    std::string connect_id(const std::string& peer) const;
    Json directory() const;
    std::optional<Json> handle(std::uint64_t c, const Identity& identity, const Json& request);
};
}
