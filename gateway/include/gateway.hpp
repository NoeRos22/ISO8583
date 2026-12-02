#pragma once

#include <netinet/in.h>

#include <string>

namespace payment_gateway {

// Owns the listening socket and starts one independent worker per client.
// It knows nothing about ISO 8583 fields or message boundaries.
class Gateway {
public:
    // Creates, binds and listens. Throws std::runtime_error on failure.
    Gateway(const sockaddr_in& listen_address, const sockaddr_in& authorizer_address);
    ~Gateway();

    Gateway(const Gateway&) = delete;
    Gateway& operator=(const Gateway&) = delete;

    void run();  // Accept clients until the process is stopped.

private:
    int listener_ = -1;
    sockaddr_in authorizer_address_{};
};

// "127.0.0.1:8500" style text for log lines.
std::string to_string(const sockaddr_in& address);

}  // namespace payment_gateway