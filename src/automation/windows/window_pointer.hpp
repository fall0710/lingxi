#pragma once

#include <Windows.h>

#include <array>
#include <cstdint>
#include <future>
#include <mutex>
#include <optional>
#include <thread>

namespace lingxi {

int64_t captureClock();

struct WindowPointerEvent {
    enum class Type { down, up, discarded };
    Type type;
    POINT point{};
    SIZE client{};
    int64_t time{};
};

class WindowPointerEvents {
public:
    explicit WindowPointerEvents(HWND window);
    ~WindowPointerEvents();

    std::optional<WindowPointerEvent> next();

private:
    static LRESULT CALLBACK callback(int code, WPARAM message, LPARAM details);
    void run(std::promise<DWORD> ready);
    void handle(WPARAM message, const POINT& point);
    std::optional<WindowPointerEvent> position(WindowPointerEvent::Type type, POINT point) const;
    void push(const WindowPointerEvent& event);

    static thread_local WindowPointerEvents* listener_;
    const HWND window_;
    std::optional<POINT> down_;
    std::array<WindowPointerEvent, 32> queue_{};
    std::mutex mutex_;
    size_t start_{};
    size_t count_{};
    bool overflow_{};
    DWORD threadId_{};
    std::thread thread_;
};

} // namespace lingxi
