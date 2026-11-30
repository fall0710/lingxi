#include "automation/windows/window_pointer.hpp"
#include "automation/windows/uia.hpp"

#include <cstdlib>

namespace lingxi {
namespace {

bool moved(POINT start, POINT current) {
    constexpr int clickSlop = 8;
    return std::abs(start.x - current.x) > clickSlop || std::abs(start.y - current.y) > clickSlop;
}

} // namespace

int64_t captureClock() {
    LARGE_INTEGER count{}, frequency{};
    QueryPerformanceCounter(&count);
    QueryPerformanceFrequency(&frequency);
    constexpr int64_t unitsPerSecond = 10'000'000;
    return count.QuadPart / frequency.QuadPart * unitsPerSecond +
        count.QuadPart % frequency.QuadPart * unitsPerSecond / frequency.QuadPart;
}

thread_local WindowPointerEvents* WindowPointerEvents::listener_{};

WindowPointerEvents::WindowPointerEvents(HWND window) : window_(window) {
    std::promise<DWORD> ready;
    auto started = ready.get_future();
    thread_ = std::thread(&WindowPointerEvents::run, this, std::move(ready));
    threadId_ = started.get();
    if (!threadId_) {
        thread_.join();
        throw AutomationError("visualMouseListenerUnavailable");
    }
}

WindowPointerEvents::~WindowPointerEvents() {
    PostThreadMessageW(threadId_, WM_QUIT, 0, 0);
    thread_.join();
}

void WindowPointerEvents::run(std::promise<DWORD> ready) {
    if (!SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
        ready.set_value(0);
        return;
    }
    MSG message{};
    PeekMessageW(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
    listener_ = this;
    const auto hook = SetWindowsHookExW(WH_MOUSE_LL, callback, GetModuleHandleW(nullptr), 0);
    ready.set_value(hook ? GetCurrentThreadId() : 0);
    if (hook) {
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        UnhookWindowsHookEx(hook);
    }
    listener_ = nullptr;
}

LRESULT CALLBACK WindowPointerEvents::callback(int code, WPARAM message, LPARAM details) {
    if (code == HC_ACTION && listener_ && details &&
        (message == WM_LBUTTONDOWN || message == WM_LBUTTONUP || message == WM_MOUSEMOVE)) {
        const auto& mouse = *reinterpret_cast<const MSLLHOOKSTRUCT*>(details);
        listener_->handle(message, mouse.pt);
    }
    return CallNextHookEx(nullptr, code, message, details);
}

std::optional<WindowPointerEvent> WindowPointerEvents::position(WindowPointerEvent::Type type, POINT point) const {
    const auto time = captureClock();
    const auto hit = WindowFromPhysicalPoint(point);
    POINT origin{};
    RECT client{};
    GUITHREADINFO thread{};
    thread.cbSize = sizeof(thread);
    if (!hit || GetAncestor(hit, GA_ROOT) != window_ || GetForegroundWindow() != window_ ||
        !GetGUIThreadInfo(0, &thread) || (thread.hwndCapture && GetAncestor(thread.hwndCapture, GA_ROOT) != window_) ||
        !GetClientRect(window_, &client) || !ClientToScreen(window_, &origin)) return std::nullopt;
    point.x -= origin.x;
    point.y -= origin.y;
    if (!PtInRect(&client, point)) return std::nullopt;
    return WindowPointerEvent{type, point, {client.right, client.bottom}, time};
}

void WindowPointerEvents::handle(WPARAM message, const POINT& point) {
    using Type = WindowPointerEvent::Type;
    if (message == WM_LBUTTONDOWN) {
        if (down_) push({Type::discarded});
        down_.reset();
        if (GetForegroundWindow() != window_) return;
        if (const auto event = position(Type::down, point)) {
            down_ = point;
            push(*event);
        }
        return;
    }
    if (!down_) return;
    if (GetForegroundWindow() != window_ || moved(*down_, point)) {
        push({Type::discarded});
        down_.reset();
    } else if (message == WM_LBUTTONUP) {
        push(position(Type::up, point).value_or(WindowPointerEvent{Type::discarded}));
        down_.reset();
    }
}

void WindowPointerEvents::push(const WindowPointerEvent& event) {
    const std::lock_guard lock(mutex_);
    if (count_ == queue_.size()) {
        overflow_ = true;
    } else {
        queue_[(start_ + count_) % queue_.size()] = event;
        ++count_;
    }
}

std::optional<WindowPointerEvent> WindowPointerEvents::next() {
    const std::lock_guard lock(mutex_);
    if (overflow_) throw AutomationError("visualMouseEventsOverflow");
    if (count_ == 0) return std::nullopt;
    const auto event = queue_[start_];
    start_ = (start_ + 1) % queue_.size();
    --count_;
    return event;
}

} // namespace lingxi
