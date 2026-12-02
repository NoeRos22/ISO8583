#include "gateway.hpp"

#include <arpa/inet.h>

#include <csignal>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

// Converts an "x.x.x.x:port" argument into an IPv4 socket address.
sockaddr_in parse_endpoint(const std::string& text) {
    const auto colon = text.find(':');
    if (colon == std::string::npos || text.find(':', colon + 1) != std::string::npos) {
        throw std::runtime_error("expected x.x.x.x:port, got '" + text + "'");
    }
    const std::string host = text.substr(0, colon);
    const std::string port_text = text.substr(colon + 1);

    if (port_text.empty() || port_text.size() > 5 ||
        port_text.find_first_not_of("0123456789") != std::string::npos) {
        throw std::runtime_error("invalid port '" + port_text + "' in '" + text + "'");
    }
    const unsigned long port = std::stoul(port_text);
    if (port == 0 || port > 65535) {
        throw std::runtime_error("port " + port_text + " is out of range (1-65535)");
    }

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<std::uint16_t>(port));
    // inet_pton() accepts only strict dotted-quad IPv4 (e.g. 127.0.0.1).
    if (inet_pton(AF_INET, host.c_str(), &address.sin_addr) != 1) {
        throw std::runtime_error("invalid IPv4 address '" + host + "' in '" + text + "'");
    }
    return address;
}

}  // namespace

int main(int argc, char* argv[]) {
    if (argc != 3) {
        std::cerr << "Usage: gateway LISTEN_IPV4:PORT AUTHORIZER_IPV4:PORT\n"
                  << "Example: ./gateway 0.0.0.0:8500 127.0.0.1:8600\n";
        return 2;
    }

    sockaddr_in listen_address{};
    sockaddr_in authorizer_address{};
    try {
        listen_address = parse_endpoint(argv[1]);
        authorizer_address = parse_endpoint(argv[2]);
    } catch (const std::exception& error) {
        std::cerr << "gateway: " << error.what() << "\n"
                  << "Usage: gateway LISTEN_IPV4:PORT AUTHORIZER_IPV4:PORT\n";
        return 2;
    }

    // Safety net: a write to a closed socket must return EPIPE, not kill the
    // process. (send() also uses MSG_NOSIGNAL.)
    std::signal(SIGPIPE, SIG_IGN);

    try {
        payment_gateway::Gateway gateway(listen_address, authorizer_address);
        gateway.run();
    } catch (const std::exception& error) {
        std::cerr << "gateway: " << error.what() << '\n';
        return 1;
    }
}