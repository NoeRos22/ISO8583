#pragma once
#include <boost/asio.hpp>
#include <array>
#include <chrono>
#include <cstddef>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "database.hpp"
namespace payment_gateway {
namespace asio = boost::asio;
using tcp = asio::ip::tcp;
struct ParsedMessage;
class Session : public std::enable_shared_from_this<Session> {
public:
    Session(asio::io_context& io, tcp::endpoint destination);
    tcp::socket& client();
    void start();
private:
    using Clock = std::chrono::steady_clock;
    using Finished = std::vector<std::pair<std::string, Clock::time_point>>;  // label + start time
    struct InFlight { Clock::time_point started; std::shared_ptr<asio::steady_timer> timer; };
    struct ClientWrite { std::string bytes; std::function<void()> done; };

    void record_transaction(const ParsedMessage& msg, const char* direction, const std::string& local_code = {});
    void read_client();
    void read_authorizer();
    void handle_request(const std::string& frame, std::string& upstream, std::string& replies);
    void send_batch(std::string upstream, std::string replies);
    void send_to_client(std::string bytes, std::function<void()> done);
    void write_client_front();
    void wait_for_response(const ParsedMessage& request, Clock::time_point started);
    static void half_close(tcp::socket& socket);
    void finish_if_done();
    void stop();
    void observe_frames(std::string& pending, const char* data, std::size_t size, Finished& finished);
    std::unique_ptr<Database> database_;
    tcp::socket client_;
    tcp::socket authorizer_;
    tcp::endpoint destination_;
    std::array<char,16384> to_authorizer_{};
    std::array<char,16384> to_client_{};
    std::string pending_requests_;
    std::string pending_responses_;
    std::deque<ClientWrite> client_writes_;      // one writer for the client socket
    std::map<std::string, InFlight> in_flight_;  // forwarded requests, key STAN+RRN
    std::chrono::milliseconds upstream_timeout_;
    bool closing_ = false;                       // stop after the current batch is written
    bool client_eof_ = false;
    bool authorizer_eof_ = false;
    bool stopped_ = false;
};
void serve_client(tcp::socket::native_handle_type fd, tcp::endpoint destination);
}