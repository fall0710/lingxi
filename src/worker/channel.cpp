#include "worker/channel.hpp"

#include <Windows.h>

#include <iostream>
#include <set>
#include <vector>

namespace lingxi {
namespace {

std::wstring decodeUtf8(const std::string& bytes) {
    if (bytes.empty() || bytes.find('\0') != std::string::npos) {
        throw json::Invalid("invalidJsonMessage");
    }
    const auto size = static_cast<int>(bytes.size());
    const auto length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), size, nullptr, 0);
    if (!length) {
        throw json::Invalid("invalidUtf8");
    }
    std::wstring text(length, L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), size, text.data(), length) != length) {
        throw json::Invalid("invalidUtf8");
    }
    return text;
}

struct JsonFrame {
    wchar_t closing;
    std::set<std::wstring> members{};
};

// Check object keys before WinRT's DOM parser collapses duplicate names.
void checkJsonMembers(std::wstring_view input) {
    std::vector<JsonFrame> frames;
    for (size_t index = 0; index < input.size(); ++index) {
        const auto current = input[index];
        if (current == L'{' || current == L'[') {
            if (frames.size() == 24) {
                throw json::Invalid("jsonNestingLimit");
            }
            frames.push_back({current == L'{' ? L'}' : L']'});
        } else if (current == L'}' || current == L']') {
            if (frames.empty() || frames.back().closing != current) {
                throw json::Invalid("invalidJsonMessage");
            }
            frames.pop_back();
        } else if (current == L'"') {
            const size_t start = index;
            for (++index; index < input.size() && input[index] != L'"'; ++index) {
                if (input[index] == L'\\') {
                    ++index;
                }
            }
            if (index >= input.size()) {
                throw json::Invalid("invalidJsonMessage");
            }
            const auto next = input.find_first_not_of(L" \t\r\n", index + 1);
            if (!frames.empty() && frames.back().closing == L'}' &&
                next != std::wstring_view::npos && input[next] == L':') {
                const auto key = json::JsonValue::Parse(
                    json::hstring(input.substr(start, index - start + 1))).GetString();
                if (!frames.back().members.emplace(key).second) {
                    throw json::Invalid("duplicateJsonMember");
                }
            }
        }
    }
}

} // namespace

bool InputChannel::push(std::string line) {
    {
        std::lock_guard lock(mutex_);
        if (closed_ || pending_.size() == 64) {
            return false;
        }
        pending_.push_back(std::move(line));
    }
    changed_.notify_one();
    return true;
}

void InputChannel::close() {
    {
        std::lock_guard lock(mutex_);
        closed_ = true;
    }
    changed_.notify_one();
}

std::optional<std::string> InputChannel::takeUntil(Clock::time_point deadline) {
    std::unique_lock lock(mutex_);
    changed_.wait_until(lock, deadline, [this] { return closed_ || !pending_.empty(); });
    if (pending_.empty()) {
        return std::nullopt;
    }
    auto next = std::move(pending_.front());
    pending_.pop_front();
    return next;
}

bool InputChannel::disconnected() {
    std::lock_guard lock(mutex_);
    return closed_ && pending_.empty();
}

bool InputChannel::hasPending() {
    std::lock_guard lock(mutex_);
    return closed_ || !pending_.empty();
}

void Output::send(const json::JsonObject& message) {
    std::cout << winrt::to_string(message.Stringify()) << '\n' << std::flush;
}

json::JsonObject Output::event(std::wstring_view type, std::wstring_view requestId) {
    json::JsonObject message;
    json::put(message, L"schemaVersion", 1);
    json::put(message, L"event", type);
    json::put(message, L"requestId", requestId);
    return message;
}

void Output::reject(std::wstring_view requestId, std::string_view code) {
    auto message = event(L"rejected", requestId);
    json::put(message, L"code", winrt::to_hstring(code));
    send(message);
}

std::optional<Request> Request::read(const std::string& line) {
    std::wstring id;
    try {
        const auto text = decodeUtf8(line);
        checkJsonMembers(text);
        json::JsonObject body = json::JsonObject::Parse(json::hstring(text));
        id = json::identifier(body, L"requestId");
        json::integer(body, L"schemaVersion", 1, 1);
        return Request{id, json::identifier(body, L"command"), std::move(body)};
    } catch (const json::Invalid& error) {
        Output::reject(id, error.what());
    } catch (const winrt::hresult_error&) {
        Output::reject(id, "invalidJsonMessage");
    }
    return std::nullopt;
}

} // namespace lingxi
