#include "session.hpp"

#include "gateway.hpp"
#include "logger.hpp"

#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <string>

namespace payment_gateway {
namespace {

// send() may accept fewer bytes than asked, so keep going until all are out.
// MSG_NOSIGNAL turns "peer already closed" into EPIPE instead of a SIGPIPE
// that would kill the whole process (and every other client with it).
bool send_all(int fd, const char* data, std::size_t length) {
    while (length > 0) {
        const ssize_t sent = send(fd, data, length, MSG_NOSIGNAL);
        if (sent == -1) {
            if (errno == EINTR) continue;  // interrupted: try again
            return false;                  // broken connection
        }
        data += sent;
        length -= static_cast<std::size_t>(sent);
    }
    return true;
}

// One direction of the relay. The bytes are never inspected: no framing and
// no ISO 8583 parsing, so recv() boundaries do not matter.
struct Direction {
    int from;
    int to;
    const char* name;
    bool open = true;  // false once `from` has reached end of stream
    std::uint64_t bytes = 0;
};

// How long to wait for the second side to finish after the first one closed.
constexpr int kCloseTimeoutMs = 5000;

// Relays until both directions are finished or an error occurs.
// Returns the reason the session ended (for the log).
std::string relay(Direction (&directions)[2]) {
    char buffer[16384];

    while (directions[0].open || directions[1].open) {
        // Wait on both sockets at once: bytes may arrive on either side at
        // any time (TCP is full duplex).
        pollfd fds[2];
        for (int i = 0; i < 2; ++i) {
            fds[i].fd = directions[i].from;
            fds[i].events = directions[i].open ? POLLIN : 0;
            fds[i].revents = 0;
        }
        // Idle persistent connections are normal, so no timeout while both
        // sides are open. After a half-close, the other side gets a limit.
        const bool both_open = directions[0].open && directions[1].open;
        const int ready = poll(fds, 2, both_open ? -1 : kCloseTimeoutMs);
        if (ready == -1) {
            if (errno == EINTR) continue;
            return std::string("poll() failed: ") + std::strerror(errno);
        }
        if (ready == 0) {
            return "timed out waiting for the other side to close";
        }

        for (int i = 0; i < 2; ++i) {
            Direction& d = directions[i];
            if (fds[i].revents == 0) continue;
            if (!d.open) {
                // Not polling for input here, so this is a hang-up or error.
                return std::string(d.name) + ": connection reset after close";
            }

            // Readiness only means recv() will not block. It may return part
            // of a message, or one message plus part of the next one.
            const ssize_t received = recv(d.from, buffer, sizeof buffer, 0);
            if (received > 0) {
                // Forward exactly `received` bytes (zero bytes included).
                if (!send_all(d.to, buffer, static_cast<std::size_t>(received))) {
                    return std::string(d.name) + ": send failed: " + std::strerror(errno);
                }
                d.bytes += static_cast<std::uint64_t>(received);
            } else if (received == 0) {
                // The sender closed its side. Pass the close on (half-close)
                // so the receiver can still send its final bytes back.
                d.open = false;
                shutdown(d.to, SHUT_WR);
            } else if (errno != EINTR) {
                return std::string(d.name) + ": recv failed: " + std::strerror(errno);
            }
        }
    }
    return "both sides closed";
}

}  // namespace

void serve_client(int client_fd, sockaddr_in client_address, sockaddr_in authorizer_address) {
    const std::string client_name = to_string(client_address);
    Logger::log("INFO", "Client " + client_name + " connected");

    // Each client gets its own authorizer connection: no socket is shared
    // between threads, so the forwarding code needs no mutex.
    const int authorizer_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (authorizer_fd == -1 ||
        connect(authorizer_fd, reinterpret_cast<const sockaddr*>(&authorizer_address),
                sizeof authorizer_address) == -1) {
        // Reject this one session; the gateway and other clients keep running.
        Logger::log("ERROR", "Client " + client_name + ": cannot reach authorizer " +
                                 to_string(authorizer_address) + ": " + std::strerror(errno));
        if (authorizer_fd != -1) close(authorizer_fd);
        close(client_fd);
        return;
    }

    Direction directions[2] = {
        {client_fd, authorizer_fd, "client->authorizer"},
        {authorizer_fd, client_fd, "authorizer->client"},
    };
    const std::string reason = relay(directions);

    // Session over: close both sockets of this session, and only this session.
    close(client_fd);
    close(authorizer_fd);
    Logger::log("INFO", "Client " + client_name + " closed (" + reason + "), " +
                            std::to_string(directions[0].bytes) + " bytes to authorizer, " +
                            std::to_string(directions[1].bytes) + " bytes to client");
}

}  // namespace payment_gateway