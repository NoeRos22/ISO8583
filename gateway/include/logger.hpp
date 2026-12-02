#pragma once

#include <chrono>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>

// C++17. Every call is serialized, including std::localtime(), which may
// refer to shared internal storage on some implementations.
class Logger {
public:
    static void log(const std::string& level, const std::string& message) {
        static std::mutex log_mutex;
        std::lock_guard<std::mutex> guard(log_mutex);

        const auto now = std::chrono::system_clock::now();
        const std::time_t when = std::chrono::system_clock::to_time_t(now);

        std::ostringstream line;
        line << '[' << std::put_time(std::localtime(&when), "%Y-%m-%d %H:%M:%S")
             << "] [" << level << "] [thread " << std::this_thread::get_id()
             << "] " << message << '\n';
        std::cout << line.str() << std::flush;
    }
};