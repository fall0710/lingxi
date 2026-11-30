#pragma once

#include <Windows.h>

#include <optional>
#include <string>

namespace lingxi {

struct WindowIdentity {
    DWORD processId;
    std::wstring image;
    std::wstring className;
    std::wstring title;
};

std::optional<WindowIdentity> identifyWindow(HWND window, bool allowOwned = false);
std::optional<WindowIdentity> identifyHostedSurface(HWND window, HWND root);
std::optional<DWORD> processIntegrityLevel(DWORD processId);
bool isOwnedBy(HWND window, HWND owner, DWORD processId);

} // namespace lingxi
