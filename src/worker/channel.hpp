#pragma once

#include "workflow/json.hpp"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>

namespace lingxi {

using Clock = std::chrono::steady_clock;

class InputChannel {
public:
    bool push(std::string line);
    void close();
    std::optional<std::string> takeUntil(Clock::time_point deadline);
    bool disconnected();
    bool hasPending();

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<std::string> pending_;
    bool closed_{};
};

class Output {
public:
    static void send(const json::JsonObject& message);
    static json::JsonObject event(std::wstring_view type, std::wstring_view requestId);
    static void reject(std::wstring_view requestId, std::string_view code);
};

struct Request {
    std::wstring id;
    std::wstring command;
    json::JsonObject body;

    static std::optional<Request> read(const std::string& line);
};

} // namespace lingxi
