#include "gateway.hpp"

#include "logger.hpp"
#include "session.hpp"

#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <thread>

namespace payment_gateway {

std::string to_string(const sockaddr_in& address) {
    char ip[INET_ADDRSTRLEN] = "?";
    inet_ntop(AF_INET, &address.sin_addr, ip, sizeof ip);
    return std::string(ip) + ":" + std::to_string(ntohs(address.sin_port));
}

Gateway::Gateway(const sockaddr_in& listen_address, const sockaddr_in& authorizer_address)
    : authorizer_address_(authorizer_address) {
    listener_ = socket(AF_INET, SOCK_STREAM, 0);
    if (listener_ == -1) {
        throw std::runtime_error(std::string("socket() failed: ") + std::strerror(errno));
    }

    // Lets the gateway restart on the same port right away.
    int yes = 1;
    setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);

    if (bind(listener_, reinterpret_cast<const sockaddr*>(&listen_address),
             sizeof listen_address) == -1 ||
        listen(listener_, 64) == -1) {
        const std::string reason = std::strerror(errno);
        close(listener_);
        throw std::runtime_error("cannot listen on " + to_string(listen_address) + ": " +
                                 reason);
    }
    Logger::log("INFO", "Listening on " + to_string(listen_address) +
                            ", authorizer is " + to_string(authorizer_address_));
}

Gateway::~Gateway() {
    if (listener_ != -1) close(listener_);
}

void Gateway::run() {
    for (;;) {
        // accept() blocks until a client arrives. Only this loop waits here;
        // existing clients keep running in their own threads.
        sockaddr_in client_address{};
        socklen_t length = sizeof client_address;
        const int client_fd =
            accept(listener_, reinterpret_cast<sockaddr*>(&client_address), &length);
        if (client_fd == -1) {
            if (errno != EINTR) {
                Logger::log("ERROR", std::string("accept() failed: ") + std::strerror(errno));
            }
            continue;  // The listening socket stays open: keep accepting.
        }

        // The accepted socket now belongs to its worker thread.
        try {
            std::thread(serve_client, client_fd, client_address, authorizer_address_).detach();
        } catch (const std::exception& error) {
            Logger::log("ERROR", std::string("Cannot start worker: ") + error.what());
            close(client_fd);  // No worker exists to own this descriptor.
        }
    }
}

}  // namespace payment_gateway