#pragma once

#include <chrono>
#include <ctime>
#include <deque>
#include <functional>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace xsp {

class Logger {
public:
    using SinkFn = std::function<void(const std::string&)>;

    static Logger& instance() {
        static Logger inst;
        return inst;
    }

    void set_sink(SinkFn fn) {
        std::lock_guard<std::mutex> lk(mu_);
        sink_ = std::move(fn);
    }

    void set_console_echo(bool enabled) {
        std::lock_guard<std::mutex> lk(mu_);
        console_echo_ = enabled;
    }

    void log(const std::string& msg) {
        auto now = std::chrono::system_clock::now();
        std::time_t tt = std::chrono::system_clock::to_time_t(now);
        std::tm local_tm{};
        localtime_s(&local_tm, &tt);

        std::ostringstream oss;
        oss << "[" << std::setfill('0')
            << std::setw(2) << local_tm.tm_hour << ":"
            << std::setw(2) << local_tm.tm_min << ":"
            << std::setw(2) << local_tm.tm_sec << "] " << msg;
        std::string line = oss.str();

        SinkFn sink_copy;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (console_echo_) {
                std::cout << line << "\n";
                std::cout.flush();
            }
            history_.push_back(line);
            if (history_.size() > 600) history_.pop_front();
            sink_copy = sink_;
        }
        if (sink_copy) sink_copy(line);
    }

    std::vector<std::string> snapshot() {
        std::lock_guard<std::mutex> lk(mu_);
        return {history_.begin(), history_.end()};
    }

    void clear_history() {
        std::lock_guard<std::mutex> lk(mu_);
        history_.clear();
    }

private:
    std::mutex mu_;
    std::deque<std::string> history_;
    SinkFn sink_;
    bool console_echo_ = true;
};

inline void log_info(const std::string& msg) {
    Logger::instance().log(msg);
}

} // namespace xsp
