#include "logger.hpp"

#include <chrono>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <mutex>

namespace payment_gateway {
namespace {
std::mutex log_mutex;
}

void log(const std::string& message) {
    std::lock_guard<std::mutex> guard(log_mutex);
    const auto now = std::chrono::system_clock::now();
    const auto whole_seconds = std::chrono::floor<std::chrono::seconds>(now);
    const auto seconds = std::chrono::system_clock::to_time_t(whole_seconds);
    const auto micros = std::chrono::duration_cast<std::chrono::microseconds>(
        now - whole_seconds);

    std::tm local_time{};
#ifdef _WIN32
    localtime_s(&local_time, &seconds);
#else
    localtime_r(&seconds, &local_time);
#endif

    const auto old_fill = std::cerr.fill();
    std::cerr << '[' << std::put_time(&local_time, "%Y-%m-%d %H:%M:%S")
              << '.' << std::setfill('0') << std::setw(6) << micros.count()
              << "] [gateway] " << message << '\n';
    std::cerr.fill(old_fill);
}
}