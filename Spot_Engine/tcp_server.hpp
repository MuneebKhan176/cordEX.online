#pragma once

// Persistent newline-delimited TCP connection handling.
#include "engine.hpp"

#include <asio.hpp>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using asio::ip::tcp;

inline void handleConnection(tcp::socket socket, Engine& engine) {
    std::cout << "Node.js connected (shared connection): " << socket.remote_endpoint() << "\n";

    asio::streambuf buffer;

    while (true) {
        asio::error_code ec;
        asio::read_until(socket, buffer, '\n', ec);
        if (ec) {
            std::cout << "Connection closed by Node (" << ec.message() << ")\n\n";
            break;
        }

        std::istream is(&buffer);
        std::string line;
        std::getline(is, line);
        if (line.empty()) continue;

        std::cout << "Received: " << line << "\n";

        try {
            InboundPacket packet = parseInbound(line);
            std::vector<std::string> replies = engine.handlePacket(packet);

            std::ostringstream batch;
            for (auto& r : replies) batch << r << "\n";
            std::string outBytes = batch.str();
            if (!outBytes.empty()) {
                asio::write(socket, asio::buffer(outBytes));
            }

            std::cout << "-> sent " << replies.size() << " reply line(s)\n\n";
        } catch (std::exception& msgEx) {
            std::cerr << "Failed to process message: " << msgEx.what() << "\n\n";
        }
    }
}

