#pragma once

#include <netinet/in.h>

namespace payment_gateway {

// Worker entry point, one per accepted client. It takes ownership of
// client_fd, opens a dedicated connection to the authorizer, relays bytes in
// both directions without changing them, and closes both sockets when the
// session ends. Errors end this session only.
void serve_client(int client_fd, sockaddr_in client_address, sockaddr_in authorizer_address);

}  // namespace payment_gateway