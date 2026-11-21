#include "nodedeck/tcp.hpp"
#include <algorithm>
#include <chrono>
#include <deque>
#include <limits>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#ifdef ESP_PLATFORM
#include <lwip/sockets.h>
#include <lwip/netdb.h>
#else
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#endif
#include <fcntl.h>
#include <cerrno>
#endif

namespace nodedeck { namespace {
#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket invalid_socket = INVALID_SOCKET;
void close_socket(Socket s) { closesocket(s); }
bool would_block() { return WSAGetLastError() == WSAEWOULDBLOCK; }
void nonblocking(Socket s) { u_long on = 1; if (ioctlsocket(s, FIONBIO, &on)) throw std::runtime_error("Nonblocking socket failed"); }
void initialize() { static const int result = [] { WSADATA data; return WSAStartup(MAKEWORD(2, 2), &data); }(); if (result) throw std::runtime_error("Winsock failed"); }
#else
using Socket = int;
constexpr Socket invalid_socket = -1;
void close_socket(Socket s) { ::close(s); }
bool would_block() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS; }
void nonblocking(Socket s) { if (fcntl(s, F_SETFL, O_NONBLOCK) < 0) throw std::runtime_error("Nonblocking socket failed"); }
void initialize() {}
#endif
struct Handle {
    Socket value = invalid_socket;
    explicit Handle(Socket s) : value(s) {}
    ~Handle() { if (value != invalid_socket) close_socket(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};
std::uint64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
int write_socket(Socket s, const char* data, std::size_t size) {
#ifdef MSG_NOSIGNAL
    constexpr int flags = MSG_NOSIGNAL;
#else
    constexpr int flags = 0;
#endif
    return static_cast<int>(::send(s, data, static_cast<int>(std::min<std::size_t>(size, 4096)), flags));
}
[[maybe_unused]] bool ready(Socket s, bool write, unsigned timeout) {
    fd_set fds; FD_ZERO(&fds); FD_SET(s, &fds);
    timeval tv{static_cast<long>(timeout / 1000), static_cast<long>((timeout % 1000) * 1000)};
    int n = select(static_cast<int>(s + 1), write ? nullptr : &fds, write ? &fds : nullptr, nullptr, &tv);
    if (n < 0) throw std::runtime_error("Socket select failed");
    return n != 0;
}
#ifndef ESP_PLATFORM
class TcpChannel final : public Channel {
    Handle socket_;
    Framer framer_;
    std::deque<std::string> frames_;
    std::size_t limit_ = initial_message_bytes;
    unsigned timeout_;
public:
    TcpChannel(Socket socket, unsigned timeout) : socket_(socket), timeout_(timeout) {}
    void set_limit(std::size_t limit) override { limit_ = limit; framer_.set_limit(limit); }
    void send(const std::string& frame) override {
        if (frame.size() > limit_) throw ProtocolError("message_too_large", "Outbound frame limit exceeded");
        auto bytes = frame + '\n'; std::size_t offset = 0; auto until = now_ms() + timeout_;
        while (offset < bytes.size()) {
            const auto now = now_ms();
            if (now >= until || !ready(socket_.value, true, static_cast<unsigned>(until - now))) throw std::runtime_error("Send timed out");
            int n = write_socket(socket_.value, bytes.data() + offset, bytes.size() - offset);
            if (n < 0 && would_block()) continue;
            if (n <= 0) throw std::runtime_error("Socket write failed");
            offset += n;
        }
    }
    std::optional<std::string> read(unsigned timeout) override {
        auto until = now_ms() + timeout;
        while (frames_.empty()) {
            auto now = now_ms();
            if (!ready(socket_.value, false, now >= until ? 0 : static_cast<unsigned>(until - now))) return std::nullopt;
            char bytes[2048]; int n = static_cast<int>(recv(socket_.value, bytes, sizeof(bytes), 0));
            if (n < 0 && would_block()) continue;
            if (n <= 0) throw std::runtime_error("Peer disconnected");
            framer_.feed(bytes, n, [&](std::string frame) {
                if (frames_.size() >= 4) throw std::runtime_error("Receive queue limit exceeded");
                frames_.push_back(std::move(frame));
            });
            if (frames_.empty() && now_ms() >= until) return std::nullopt;
        }
        auto frame = std::move(frames_.front()); frames_.pop_front(); return frame;
    }
};
#endif
}
#ifndef ESP_PLATFORM
std::unique_ptr<Channel> tcp_connect(const std::string& host, std::uint16_t port, unsigned timeout) {
    initialize();
    addrinfo hints{}; hints.ai_family = AF_INET; hints.ai_socktype = SOCK_STREAM;
    addrinfo* addresses = nullptr;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &addresses)) throw std::runtime_error("Address lookup failed");
    std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> cleanup(addresses, freeaddrinfo);
    for (auto a = addresses; a; a = a->ai_next) {
        Handle socket(::socket(a->ai_family, a->ai_socktype, a->ai_protocol));
        if (socket.value == invalid_socket) continue;
        nonblocking(socket.value);
        auto status = ::connect(socket.value, a->ai_addr, static_cast<int>(a->ai_addrlen));
        if (status != 0 && !would_block()) continue;
        if (status != 0 && !ready(socket.value, true, timeout)) continue;
        int socket_error = 0;
#ifdef _WIN32
        int length = sizeof(socket_error);
#else
        socklen_t length = sizeof(socket_error);
#endif
        if (getsockopt(socket.value, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&socket_error), &length) || socket_error) continue;
        auto channel = std::make_unique<TcpChannel>(socket.value, timeout); socket.value = invalid_socket; return channel;
    }
    throw std::runtime_error("Cannot connect to peer");
}
#endif
void serve_tcp(Gateway& gateway, std::uint16_t port, const std::string& address, const std::function<bool()>& stop) {
    initialize();
    Handle listener(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (listener.value == invalid_socket) throw std::runtime_error("Cannot create listener");
    int reuse = 1; setsockopt(listener.value, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<char*>(&reuse), sizeof(reuse));
    sockaddr_in endpoint{}; endpoint.sin_family = AF_INET; endpoint.sin_port = htons(port);
    if (inet_pton(AF_INET, address.c_str(), &endpoint.sin_addr) != 1) throw std::invalid_argument("Bind address must be IPv4");
    if (bind(listener.value, reinterpret_cast<sockaddr*>(&endpoint), sizeof(endpoint)) || listen(listener.value, 4))
        throw std::runtime_error("Cannot bind/listen");
    nonblocking(listener.value);
    struct Peer {
        std::unique_ptr<Handle> socket;
        Framer framer;
        std::string output;
        bool closing = false;
        std::uint64_t progress = now_ms();
    };
    std::map<std::uint64_t, Peer> peers; std::uint64_t next = 1;
    auto enqueue = [&](std::uint64_t id, Outgoing outgoing) {
        auto i = peers.find(id); if (i == peers.end()) return;
        auto& p = i->second;
        auto bytes = outgoing.message.dump() + '\n';
        if (p.output.size() + bytes.size() > 2 * gateway.message_limit(id) + 2) { p.closing = true; p.output.clear(); return; }
        if (p.output.empty()) p.progress = now_ms();
        p.output += bytes; p.closing = p.closing || outgoing.close;
    };
    try {
        while (!stop()) {
            for (auto& message : gateway.tick()) enqueue(message.first, std::move(message.second));
            fd_set reads, writes; FD_ZERO(&reads); FD_ZERO(&writes); FD_SET(listener.value, &reads);
            Socket max_socket = listener.value;
            for (auto& pair : peers) {
                auto& p = pair.second; max_socket = std::max(max_socket, p.socket->value);
                if (!p.closing && p.output.empty()) FD_SET(p.socket->value, &reads);
                if (!p.output.empty()) FD_SET(p.socket->value, &writes);
            }
            timeval tv{0, 50000};
            if (select(static_cast<int>(max_socket + 1), &reads, &writes, nullptr, &tv) < 0) throw std::runtime_error("Listener select failed");
            if (FD_ISSET(listener.value, &reads)) {
                Socket accepted = accept(listener.value, nullptr, nullptr);
                if (accepted != invalid_socket) {
                    auto handle = std::make_unique<Handle>(accepted);
#ifndef _WIN32
                    if (accepted >= FD_SETSIZE) continue;
#endif
                    auto id = next++;
                    if (peers.size() < FD_SETSIZE - 1 && gateway.open(id)) {
                        nonblocking(accepted); Peer p; p.socket = std::move(handle); peers.emplace(id, std::move(p));
                    }
                }
            }
            for (auto it = peers.begin(); it != peers.end();) {
                auto id = it->first; auto& p = it->second; bool dead = false;
                try {
                    if (FD_ISSET(p.socket->value, &reads)) {
                        char bytes[2048]; int n = static_cast<int>(recv(p.socket->value, bytes, sizeof(bytes), 0));
                        if (n == 0 || (n < 0 && !would_block())) dead = true;
                        if (n > 0) p.framer.feed(bytes, n, [&](std::string frame) {
                            if (p.closing) return;
                            auto outgoing = gateway.receive(id, frame);
                            p.framer.set_limit(gateway.message_limit(id));
                            if (outgoing) enqueue(id, std::move(*outgoing));
                        });
                    }
                    if (!p.output.empty() && FD_ISSET(p.socket->value, &writes)) {
                        int n = write_socket(p.socket->value, p.output.data(), p.output.size());
                        if (n <= 0 && !would_block()) dead = true;
                        if (n > 0) { p.output.erase(0, n); p.progress = now_ms(); }
                    }
                    if (!p.output.empty() && now_ms() - p.progress > 15000) dead = true;
                } catch (...) { dead = true; }
                if (dead || (p.closing && p.output.empty())) { gateway.close(id); it = peers.erase(it); } else ++it;
            }
        }
    } catch (...) { for (auto& p : peers) gateway.close(p.first); throw; }
    for (auto& p : peers) gateway.close(p.first);
}
}
