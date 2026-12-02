# TCP Gateway Skeleton (Week 10, Day 2)

A C++17 TCP proxy that accepts client connections and relays the byte stream,
unchanged and in both directions, to an ISO 8583 authorizer. 

## Dependencies

- Linux (POSIX sockets, `poll()`)
- A C++17 compiler
- CMake 3.16 or newer
- Python 3.9 or newer to run the tests (standard library only)

## Build

From a clean clone:

```sh
cd gateway
cmake -S . -B build
cmake --build build
```

The executable is **`build/gateway`**.


## Run

```sh
./build/gateway <listen-ipv4:port> <authorizer-ipv4:port>
./build/gateway 0.0.0.0:8500 127.0.0.1:8600
```

- Argument 1 is the IPv4 interface and port the gateway listens on.
- Argument 2 is the IPv4 address and port of the authorizer.

Invalid arguments are rejected with a message and exit code 2, for example:

```
$ ./build/gateway 127.0.0.1 127.0.0.1:8600
gateway: expected x.x.x.x:port, got '127.0.0.1'
Usage: gateway LISTEN_IPV4:PORT AUTHORIZER_IPV4:PORT
```

If the listening port cannot be bound (for example, it is already in use), the
gateway prints the reason and exits with code 1. Logs go to stdout through the
supplied `logger.hpp` (timestamp, level, thread id). Payment bytes are never
logged, only byte counts.

## Tests

```sh
# Public suite (P1-P5)
python3 public/test_gateway.py --gateway-cmd './build/gateway {listen} {authorizer}'
```

## Project layout

```
CMakeLists.txt
include/
  gateway.hpp      Gateway class: listening socket + accept loop
  session.hpp      serve_client(): one client session
  logger.hpp       supplied thread-safe logger (unchanged)
src/
  main.cpp         argument parsing, SIGPIPE, start the gateway
  gateway.cpp      bind/listen/accept, one detached thread per client
  session.cpp      connect to authorizer, poll() relay, cleanup
public/
  test_gateway.py  supplied public tests (unchanged)
tests/
  test_extra.py    additional black-box tests
```

## Architecture: connection ownership and concurrency

```
                        main thread
                  +---------------------+
  clients ------> | listening socket    |  accept() loop, never closes
                  +---------------------+
                     | accept() returns a new socket
                     | std::thread(serve_client, fd, ...).detach()
                     v
   worker thread 1:  client socket 1  <== poll() relay ==>  authorizer socket 1
   worker thread 2:  client socket 2  <== poll() relay ==>  authorizer socket 2
   ...
```

- **Main thread.** It owns the listening socket and runs the `accept()`
  loop. If `accept()` fails, it logs the error and keeps accepting. Each
  accepted socket is passed to a new detached worker thread, which owns it from
  then on. If the thread cannot be started, the main thread closes that socket
  and only that client is rejected.
- **Worker thread (one per client).** It opens its own dedicated TCP connection
  to the authorizer, so it owns exactly two sockets. No socket is shared
  between threads, so the forwarding code needs no mutex. The only shared
  object is the logger, which has its own mutex.
- **Relay.** `poll()` waits on both sockets at once, because TCP is full
  duplex and bytes can arrive on either side at any time. When a socket is
  readable, the worker calls `recv()` once and forwards exactly the returned
  number of bytes with `send_all()`. `send_all()` loops until every byte is
  written, because `send()` may write only part of the buffer. The gateway
  never parses or frames the data. It is a transparent relay, so it does not
  matter where `recv()` cuts the stream: fragmented and coalesced messages
  come out the other side byte for byte. Zero bytes, `0x80` and `0xFF` are
  safe because only byte counts are used, never string functions.
- **Persistent connections.** The session is not closed after a response. It
  carries as many messages as the peers send and may sit idle indefinitely.

This follows the same design as the course reference gateway (one worker per
client, a dedicated authorizer connection, independent read→write in each
direction, half-close on EOF), but uses POSIX `poll()` and `send_all()` instead
of Boost.Asio.

## Answers to the five questions

**1. Why can one `recv()` return only part of an ISO 8583 message?**
TCP is a byte stream. It guarantees order but does not keep message
boundaries.

**2. What is the difference between the listening socket and an accepted
socket?**
The listening socket is passive. It is bound to the local address and port,
put into listening mode with `listen()`, and only receives new connection
requests. Each `accept()` returns a new, separate connected socket for one
client, identified by the local and remote address pairs. That socket carries
the client's bytes and is closed when the session ends.

**3. Why does a successful `send()` not always mean that all requested bytes
were sent?**
`send()` copies data into the kernel's socket send buffer and returns how many
bytes it accepted. If the buffer has room for only part of the data (or the
call is interrupted by a signal), it returns a smaller count than requested.
That is still a success. The caller must loop over the remainder (`send_all()`).
Even a full count only means the kernel accepted the bytes. It does not mean
the peer received or processed them.

**4. How can the gateway serve several long-lived client connections
concurrently?**
It does not handle clients one at a time. The main thread only accepts
connections and gives each one its own worker thread, so a worker blocked in
`poll()` waiting on its idle client blocks only itself. Each worker owns its
own client socket, its own authorizer socket and its own buffers, so sessions
never share state.

**5. When one authorizer connection fails, what should happen to the other
active clients?**
Nothing. They should keep working. The failure is local to that session.

## Test results

Public suite (`public/test_gateway.py`), built as above on Ubuntu 24.04,
g++ 13.3:

```
test_p1_authorization (__main__.GatewayCase.test_p1_authorization) ... ok
test_p2_reuse_connection (__main__.GatewayCase.test_p2_reuse_connection) ... ok
test_p3_two_clients (__main__.GatewayCase.test_p3_two_clients) ... ok
test_p4_reconnect (__main__.GatewayCase.test_p4_reconnect) ... ok
test_p5_binary_bytes (__main__.GatewayCase.test_p5_binary_bytes) ... ok

----------------------------------------------------------------------
Ran 5 tests in 1.069s

OK
```