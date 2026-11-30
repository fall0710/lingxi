#include "automation/windows/window_identity.hpp"

#include "automation/windows/handle.hpp"
#include <cstddef>

namespace lingxi {
namespace {

std::optional<WindowIdentity> inspectWindow(HWND window, bool includeTitle) {
    DWORD pid{};
    if (!GetWindowThreadProcessId(window, &pid) || pid == 0) {
        return std::nullopt;
    }
    const Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid));
    if (!process || WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT) {
        return std::nullopt;
    }
    std::wstring image(32767, L'\0');
    DWORD length = static_cast<DWORD>(image.size());
    wchar_t className[257]{};
    if (!QueryFullProcessImageNameW(process.get(), 0, image.data(), &length) ||
        !GetClassNameW(window, className, static_cast<int>(std::size(className)))) {
        return std::nullopt;
    }
    image.resize(length);
    wchar_t title[384]{};
    if (includeTitle) GetWindowTextW(window, title, static_cast<int>(std::size(title)));
    DWORD currentPid{};
    if (!GetWindowThreadProcessId(window, &currentPid) || pid != currentPid) {
        return std::nullopt;
    }
    return WindowIdentity{pid, std::move(image), className, title};
}
} // namespace

std::optional<WindowIdentity> identifyWindow(HWND window, bool allowOwned) {
    if (!window || !IsWindowVisible(window) || GetAncestor(window, GA_ROOT) != window ||
        (!allowOwned && GetWindow(window, GW_OWNER)) || window == GetShellWindow() || window == GetDesktopWindow()) {
        return std::nullopt;
    }
    return inspectWindow(window, true);
}

std::optional<WindowIdentity> identifyHostedSurface(HWND window, HWND root) {
    if (!window || window == root || !IsChild(root, window) || !IsWindowVisible(window) ||
        GetAncestor(window, GA_ROOT) != root) return std::nullopt;
    const auto identity = inspectWindow(window, false);
    if (!identity || !IsChild(root, window) || GetAncestor(window, GA_ROOT) != root) return std::nullopt;
    return identity;
}

std::optional<DWORD> processIntegrityLevel(DWORD processId) {
    const Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId));
    HANDLE tokenHandle{};
    if (!process || !OpenProcessToken(process.get(), TOKEN_QUERY, &tokenHandle)) return std::nullopt;
    const Handle token(tokenHandle);
    alignas(TOKEN_MANDATORY_LABEL) std::byte buffer[sizeof(TOKEN_MANDATORY_LABEL) + SECURITY_MAX_SID_SIZE]{};
    DWORD length{};
    if (!GetTokenInformation(token.get(), TokenIntegrityLevel, buffer, sizeof(buffer), &length)) return std::nullopt;
    const auto sid = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(buffer)->Label.Sid;
    if (!sid || !IsValidSid(sid) || !*GetSidSubAuthorityCount(sid)) return std::nullopt;
    return *GetSidSubAuthority(sid, *GetSidSubAuthorityCount(sid) - 1);
}

bool isOwnedBy(HWND window, HWND owner, DWORD processId) {
    if (!window || !owner || window == owner || !processId) return false;
    for (int depth = 0; window && depth < 16; ++depth) {
        DWORD actual{};
        if (!GetWindowThreadProcessId(window, &actual) || actual != processId) return false;
        if (window == owner) return true;
        window = GetWindow(window, GW_OWNER);
    }
    return false;
}

} // namespace lingxi
