#include "nodedeck/tcp.hpp"
#ifdef NODEDECK_FULL
#include "nodedeck/node.hpp"
#endif
#include <cstdlib>
#include <iostream>

int main(int argc, char** argv) {
    try {
        const char* secret = std::getenv("NODEDECK_SECRET");
        if (!secret || !*secret) throw std::invalid_argument("Set NODEDECK_SECRET (development TCP has no TLS)");
        std::string bind = argc > 1 ? argv[1] : "127.0.0.1";
        auto port = argc > 2 ? std::stoi(argv[2]) : 5050;
        if (port < 1 || port > 65535) throw std::invalid_argument("Invalid port");
        auto platform = nodedeck::desktop_platform();
        nodedeck::Limits limits; limits.sessions = 16; limits.operations = 64; limits.dedup_entries = 256;
#ifdef NODEDECK_FULL
        // Optional single-peer node example: bind port peer-id peer-host peer-port.
        // Peer secret is separate from the upstream credential.
        if (argc == 6) {
            const char* peer_secret = std::getenv("NODEDECK_PEER_SECRET");
            if (!peer_secret || !*peer_secret) throw std::invalid_argument("Set NODEDECK_PEER_SECRET");
            auto peer_port = std::stoi(argv[5]);
            if (peer_port < 1 || peer_port > 65535) throw std::invalid_argument("Invalid peer port");
            nodedeck::Node node("cpp-node", "C++ routing node", secret, platform, limits);
            std::string host = argv[4];
            node.add_peer({argv[3], argv[3], peer_secret, "Configured peer", [host, peer_port] { return nodedeck::tcp_connect(host, static_cast<std::uint16_t>(peer_port)); }});
            std::cout << "Node listening on " << bind << ':' << port << std::endl;
            nodedeck::serve_tcp(node, static_cast<std::uint16_t>(port), bind); return 0;
        }
#endif
        nodedeck::Executor gateway("cpp-executor", "C++ executor", secret, platform, limits);
        nodedeck::Command echo; echo.id = "device.echo"; echo.title = "Echo";
        echo.parameters["properties"] = {{"message", {{"type", "string"}, {"maxLength", 256}}}};
        echo.parameters["required"] = {"message"}; echo.result = echo.parameters;
        echo.handler = [](const nodedeck::Json& args) { return args; };
        gateway.add(std::move(echo));
        std::cout << "Executor listening on " << bind << ':' << port << std::endl;
        nodedeck::serve_tcp(gateway, static_cast<std::uint16_t>(port), bind);
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
