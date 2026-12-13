// CryptoTrade Spot Engine entry point.
// The protocol, order book, engine orchestration, and TCP server live in
// focused modules in this directory. Runtime behavior and wire format are
// preserved.

#define ASIO_STANDALONE

#include <asio.hpp>
#include <iostream>
#include <utility>

#include "tcp_server.hpp"

int main() {
    try {
        asio::io_context io;
        tcp::acceptor acceptor(io, tcp::endpoint(tcp::v4(), 9000));
        Engine engine;

        std::cout << "=====================================\n";
        std::cout << " CryptoTrade Spot Trading Engine Started\n";
        std::cout << " Listening on port 9000...\n";
        std::cout << " Expecting one shared connection from Node.\n";
        std::cout << "=====================================\n\n";

        while (true) {
            tcp::socket socket(io);
            acceptor.accept(socket);
            handleConnection(std::move(socket), engine);
        }
    } catch (std::exception& e) {
        std::cerr << "Fatal error: " << e.what() << std::endl;
    }

    return 0;
}
