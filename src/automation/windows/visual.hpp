#pragma once

#include "automation/windows/uia.hpp"
#include "automation/windows/window_pointer.hpp"

#include <memory>

namespace lingxi {

class ScopedVisual {
public:
    ScopedVisual(DWORD processId, HWND window, DesktopApplication application);
    ~ScopedVisual();

    void requireForeground() const;
    bool refresh();
    bool hit(POINT point) const;
    std::optional<VisualClick> beginClick(const WindowPointerEvent& event) const;
    ScreenSignature screen() const;
    int64_t frameTime() const;
    void verifyBefore(const VisualClick& click);
    bool verifyAfter(const VisualClick& click);
    void aim(const VisualClick& click);
    void requestFreshFrame();
    void click(const VisualClick& click, std::chrono::steady_clock::time_point deadline, bool& dispatched);

private:
    struct Capture;
    RECT bounds() const;
    RECT verifySize(const VisualClick& click) const;

    const DWORD processId_;
    const HWND window_;
    const DesktopApplication application_;
    std::unique_ptr<Capture> capture_;
    std::optional<RECT> aimedBounds_;
    int64_t dispatchTime_{};
};

} // namespace lingxi
