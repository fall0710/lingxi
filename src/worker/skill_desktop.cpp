#include "worker/skill_desktop.hpp"

#include "automation/windows/skill_desktop.hpp"

#include <wincrypt.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cwctype>
#include <deque>
#include <future>
#include <map>
#include <thread>

#undef GetObject

namespace lingxi {
namespace {

using namespace std::chrono_literals;
using desktop_skill::Target;

std::wstring keyName(DWORD key) {
    switch (key) {
    case VK_RETURN: return L"Enter";
    case VK_TAB: return L"Tab";
    case VK_ESCAPE: return L"Escape";
    case VK_SPACE: return L"Space";
    case VK_BACK: return L"Backspace";
    case VK_DELETE: return L"Delete";
    case VK_LEFT: return L"Left";
    case VK_RIGHT: return L"Right";
    case VK_UP: return L"Up";
    case VK_DOWN: return L"Down";
    case VK_HOME: return L"Home";
    case VK_END: return L"End";
    case VK_PRIOR: return L"PageUp";
    case VK_NEXT: return L"PageDown";
    default: return {};
    }
}

enum class GestureType { click, move, edit, keys, copy, paste };

const Target* recordingAnchor(HWND window, const std::map<HWND, Target>& selected) {
    if (!window) return nullptr;
    const auto it = selected.find(GetAncestor(window, GA_ROOTOWNER));
    if (it == selected.end()) return nullptr;
    const auto& anchor = it->second;
    DWORD actual{};
    if (!GetWindowThreadProcessId(window, &actual) || actual != anchor.processId) return nullptr;
    return (window == anchor.window || isOwnedBy(window, anchor.window, anchor.processId)) ? &anchor : nullptr;
}

std::optional<WindowIdentity> recordingIdentity(HWND window, const Target& anchor) {
    auto main = desktop_skill::verifyTarget(anchor.window, anchor);
    if (!main || window == anchor.window) return main;
    if (!isOwnedBy(window, anchor.window, anchor.processId)) return std::nullopt;
    return identifyWindow(window, true);
}

struct Gesture {
    GestureType type;
    HWND window;
    HWND child;
    POINT point{};
    DWORD key{};
    bool ctrl{};
    bool shift{};
    bool alt{};
    int64_t time{};
    POINT clientPoint{};
    SIZE clientSize{};
    HWND anchorWindow{};
    std::optional<WindowIdentity> popupIdentity;
    DWORD receiverPid{};
    std::wstring_view mouseButton{L"left"};
    Clock::time_point pressedAt{};
};

struct MouseButton {
    int virtualKey;
    WPARAM down;
    WPARAM up;
    std::wstring_view name;
};

constexpr MouseButton mouseButtons[] = {
    {VK_LBUTTON, WM_LBUTTONDOWN, WM_LBUTTONUP, L"left"},
    {VK_RBUTTON, WM_RBUTTONDOWN, WM_RBUTTONUP, L"right"},
    {VK_MBUTTON, WM_MBUTTONDOWN, WM_MBUTTONUP, L"middle"},
};

struct ButtonState {
    std::optional<Gesture> press;
    bool sampledDown{};
    bool hookDown{};
    ULONGLONG hookAt{};
    ULONGLONG pollAt{};
    bool pollDown{};
};

int64_t epochMilliseconds() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

class GestureListener {
public:
    explicit GestureListener(const std::map<HWND, Target>& windows, bool pollingOnly)
        : windows_(windows), pollingOnly_(pollingOnly) {
        std::promise<DWORD> start;
        auto status = start.get_future();
        thread_ = std::thread(&GestureListener::loop, this, std::move(start));
        threadId_ = status.get();
        if (!threadId_) {
            thread_.join();
            throw AutomationError("recordingHooksUnavailable");
        }
    }

    ~GestureListener() {
        PostThreadMessageW(threadId_, WM_QUIT, 0, 0);
        thread_.join();
    }

    std::deque<Gesture> take() {
        const std::lock_guard lock(mutex_);
        if (overflow_) throw AutomationError("recordingQueueOverflow");
        std::deque<Gesture> result;
        result.swap(events_);
        return result;
    }

    unsigned pointerDown() const { return pointerDown_.load(); }
    unsigned keyboardDown() const { return keyboardDown_.load(); }
    unsigned queuedActions() const { return queuedActions_.load(); }
    unsigned hookPointerDown() const { return hookPointerDown_.load(); }
    unsigned polledPointerDown() const { return polledPointerDown_.load(); }
    unsigned outsidePointerDown() const { return outsidePointerDown_.load(); }
    unsigned hookKeyboardDown() const { return hookKeyboardDown_.load(); }
    unsigned hostedKeyboardDown() const { return hostedKeyboardDown_.load(); }
    bool hasMouseHook() const { return hasMouseHook_; }
    bool hasKeyboardHook() const { return hasKeyboardHook_; }
    bool hasMousePolling() const { return hasMousePolling_; }

private:
    void loop(std::promise<DWORD> start) {
        const auto dpi = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        if (!dpi) {
            start.set_value(0);
            return;
        }
        MSG message{};
        PeekMessageW(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
        listener_ = this;
        const auto mouse = pollingOnly_ ? nullptr : SetWindowsHookExW(WH_MOUSE_LL, mouseHook, GetModuleHandleW(nullptr), 0);
        const auto keyboard = SetWindowsHookExW(WH_KEYBOARD_LL, keyboardHook, GetModuleHandleW(nullptr), 0);
        const auto timer = SetTimer(nullptr, 0, 10, nullptr);
        hasMouseHook_ = mouse != nullptr;
        hasKeyboardHook_ = keyboard != nullptr;
        hasMousePolling_ = timer != 0;
        for (size_t index = 0; index < buttons_.size(); ++index) {
            buttons_[index].sampledDown = (GetAsyncKeyState(mouseButtons[index].virtualKey) & 0x8000) != 0;
        }
        const bool ready = pollingOnly_ ? hasMousePolling_ : hasMouseHook_ || hasKeyboardHook_ || hasMousePolling_;
        start.set_value(ready ? GetCurrentThreadId() : 0);
        if (ready) {
            while (GetMessageW(&message, nullptr, 0, 0) > 0) {
                if (timer && message.message == WM_TIMER && !message.hwnd && message.wParam == timer) {
                    pollMouse();
                    continue;
                }
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
        if (timer) KillTimer(nullptr, timer);
        if (keyboard) UnhookWindowsHookEx(keyboard);
        if (mouse) UnhookWindowsHookEx(mouse);
        listener_ = nullptr;
        SetThreadDpiAwarenessContext(dpi);
    }

    static LRESULT CALLBACK mouseHook(int code, WPARAM message, LPARAM data) {
        if (code == HC_ACTION && listener_ && data) {
            listener_->hookMouse(message, reinterpret_cast<const MSLLHOOKSTRUCT*>(data)->pt);
        }
        return CallNextHookEx(nullptr, code, message, data);
    }

    static LRESULT CALLBACK keyboardHook(int code, WPARAM message, LPARAM data) {
        if (code == HC_ACTION && listener_ && data && (message == WM_KEYDOWN || message == WM_SYSKEYDOWN)) {
            ++listener_->hookKeyboardDown_;
            listener_->keyboardEvent(reinterpret_cast<const KBDLLHOOKSTRUCT*>(data)->vkCode);
        }
        return CallNextHookEx(nullptr, code, message, data);
    }

    void hookMouse(WPARAM message, POINT point) {
        if (message == WM_MOUSEMOVE) {
            mouseMove(point);
            return;
        }
        for (size_t index = 0; index < buttons_.size(); ++index) {
            const auto& binding = mouseButtons[index];
            if (message != binding.down && message != binding.up) continue;
            auto& state = buttons_[index];
            const bool down = message == binding.down;
            if (down) ++hookPointerDown_;
            state.hookDown = down;
            state.hookAt = GetTickCount64();
            if (!state.pollAt || state.pollDown != down || state.hookAt - state.pollAt > 45) {
                pointerEdge(index, down, point);
            }
            return;
        }
    }

    void pollMouse() {
        for (size_t index = 0; index < buttons_.size(); ++index) {
            auto& state = buttons_[index];
            const bool down = (GetAsyncKeyState(mouseButtons[index].virtualKey) & 0x8000) != 0;
            if (down == state.sampledDown) continue;
            state.sampledDown = down;
            const auto now = GetTickCount64();
            if (state.hookAt && state.hookDown == down && now - state.hookAt <= 80) continue;
            if (!down && !state.press) continue;
            POINT point{};
            if (!GetPhysicalCursorPos(&point)) continue;
            state.pollAt = now;
            state.pollDown = down;
            if (down) ++polledPointerDown_;
            pointerEdge(index, down, point);
        }
    }

    static bool pointerScope(POINT point, HWND root, HWND child, POINT& local, RECT& client) {
        local = point;
        GUITHREADINFO gui{sizeof(gui)};
        return ScreenToClient(root, &local) && GetClientRect(root, &client) && PtInRect(&client, local) &&
            GetGUIThreadInfo(0, &gui) && (!gui.hwndCapture || gui.hwndCapture == child || IsChild(gui.hwndCapture, child));
    }

    void mouseMove(POINT point) {
        bool pressed = false;
        for (auto& state : buttons_) {
            if (!state.press) continue;
            pressed = true;
            if (std::abs(state.press->point.x - point.x) > 8 || std::abs(state.press->point.y - point.y) > 8) state.press.reset();
        }
        if (pressed) return;
        const auto child = WindowFromPhysicalPoint(point);
        const auto root = child ? GetAncestor(child, GA_ROOT) : nullptr;
        if (!root || GetForegroundWindow() != root) return;
        const auto anchor = recordingAnchor(root, windows_);
        DWORD childPid{};
        POINT local{};
        RECT client{};
        if (!anchor || !GetWindowThreadProcessId(child, &childPid) || childPid != anchor->processId ||
            !pointerScope(point, root, child, local, client)) return;
        enqueue({GestureType::move, root, child, point, 0, false, false, false, epochMilliseconds(),
                 local, {client.right, client.bottom}});
    }

    void pointerEdge(size_t index, bool down, POINT point) {
        const auto edgeAt = Clock::now();
        auto& press = buttons_[index].press;
        const auto child = WindowFromPhysicalPoint(point);
        const auto root = child ? GetAncestor(child, GA_ROOT) : nullptr;
        const auto anchor = recordingAnchor(root, windows_);
        DWORD childPid{};
        const bool allowed = anchor && GetWindowThreadProcessId(child, &childPid) &&
            (childPid == anchor->processId || IsChild(root, child));
        if (down) {
            if (allowed) ++pointerDown_;
            else ++outsidePointerDown_;
        }
        POINT local{};
        RECT client{};
        if (!allowed || !pointerScope(point, root, child, local, client)) {
            press.reset();
            return;
        }
        if (down) {
            if (press) return;
            press = Gesture{GestureType::click, root, child, point, 0, false, false, false, epochMilliseconds(),
                local, {client.right, client.bottom}};
            press->receiverPid = childPid;
            press->mouseButton = mouseButtons[index].name;
            press->pressedAt = edgeAt;
            if (root != anchor->window) {
                press->anchorWindow = anchor->window;
                wchar_t className[257]{};
                wchar_t title[384]{};
                if (GetClassNameW(root, className, static_cast<int>(std::size(className)))) {
                    GetWindowTextW(root, title, static_cast<int>(std::size(title)));
                    press->popupIdentity = WindowIdentity{anchor->processId, anchor->image, className, title};
                }
            }
        } else {
            if (press && press->window == root && press->child == child && press->receiverPid == childPid &&
                press->clientSize.cx == client.right && press->clientSize.cy == client.bottom &&
                std::abs(press->point.x - point.x) <= 8 && std::abs(press->point.y - point.y) <= 8 &&
                std::abs(press->clientPoint.x - local.x) <= 8 && std::abs(press->clientPoint.y - local.y) <= 8) {
                enqueue(*press);
            }
            press.reset();
        }
    }

    void keyboardEvent(DWORD key) {
        const auto pressedAt = Clock::now();
        const auto root = GetForegroundWindow();
        const auto anchor = recordingAnchor(root, windows_);
        GUITHREADINFO gui{sizeof(gui)};
        DWORD childPid{};
        if (!anchor || !GetGUIThreadInfo(0, &gui) || !gui.hwndFocus || GetAncestor(gui.hwndFocus, GA_ROOT) != root ||
            !GetWindowThreadProcessId(gui.hwndFocus, &childPid)) return;
        if (childPid != anchor->processId) {
            if (IsChild(root, gui.hwndFocus)) ++hostedKeyboardDown_;
            return;
        }
        ++keyboardDown_;
        const bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
        const bool alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
        const bool letter = key >= L'A' && key <= L'Z';
        GestureType type = GestureType::keys;
        DWORD recordedKey = key;
        if (ctrl && !shift && !alt && (key == L'C' || key == L'V')) {
            type = key == L'C' ? GestureType::copy : GestureType::paste;
            recordedKey = 0;
        } else if (!ctrl && !alt && (letter || (key >= L'0' && key <= L'9') ||
                   (key >= VK_NUMPAD0 && key <= VK_DIVIDE) || (key >= VK_OEM_1 && key <= VK_OEM_8) ||
                   key == VK_PACKET || key == VK_PROCESSKEY || key == VK_SPACE || key == VK_BACK || key == VK_DELETE)) {
            type = GestureType::edit;
            recordedKey = 0;
        } else if (!(letter && (ctrl || alt)) && keyName(key).empty()) {
            return;
        }
        Gesture gesture{type, root, gui.hwndFocus, {}, recordedKey, ctrl, shift, alt, epochMilliseconds()};
        gesture.pressedAt = pressedAt;
        enqueue(gesture);
    }

    void enqueue(const Gesture& gesture) {
        const std::lock_guard lock(mutex_);
        if (gesture.type == GestureType::move && !events_.empty() && events_.back().type == GestureType::move) {
            events_.back() = gesture;
        } else if (events_.size() < 160) {
            events_.push_back(gesture);
            if (gesture.type != GestureType::move) ++queuedActions_;
        } else {
            overflow_ = true;
        }
    }

    inline static thread_local GestureListener* listener_{};
    const std::map<HWND, Target>& windows_;
    const bool pollingOnly_;
    std::array<ButtonState, std::size(mouseButtons)> buttons_{};
    std::mutex mutex_;
    std::deque<Gesture> events_;
    std::atomic_uint pointerDown_{};
    std::atomic_uint keyboardDown_{};
    std::atomic_uint queuedActions_{};
    std::atomic_uint hookPointerDown_{};
    std::atomic_uint polledPointerDown_{};
    std::atomic_uint outsidePointerDown_{};
    std::atomic_uint hookKeyboardDown_{};
    std::atomic_uint hostedKeyboardDown_{};
    bool hasMouseHook_{};
    bool hasKeyboardHook_{};
    bool hasMousePolling_{};
    bool overflow_{};
    DWORD threadId_{};
    std::thread thread_;
};

std::optional<json::JsonObject> pointLocator(const Gesture& gesture) {
    const RECT rect{0, 0, gesture.clientSize.cx, gesture.clientSize.cy};
    if (!PtInRect(&rect, gesture.clientPoint)) return std::nullopt;
    json::JsonObject result;
    json::put(result, L"kind", L"point");
    json::put(result, L"x", gesture.clientPoint.x);
    json::put(result, L"y", gesture.clientPoint.y);
    json::put(result, L"width", rect.right);
    json::put(result, L"height", rect.bottom);
    if (gesture.mouseButton != L"left") json::put(result, L"button", std::wstring(gesture.mouseButton));
    return result;
}

std::wstring inputDesktopStatus() {
    const auto input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!input) return L"unavailable";
    const auto name = [](HDESK desktop) -> std::optional<std::wstring> {
        wchar_t buffer[256]{};
        DWORD length{};
        return desktop && GetUserObjectInformationW(desktop, UOI_NAME, buffer, sizeof(buffer), &length)
            ? std::optional<std::wstring>{buffer} : std::nullopt;
    };
    const auto active = name(input);
    CloseDesktop(input);
    const auto current = name(GetThreadDesktop(GetCurrentThreadId()));
    if (!active || !current) return L"unavailable";
    return *active == *current ? L"same" : L"different";
}

using EchoDigest = std::array<BYTE, 32>;

class EchoHasher {
public:
    EchoHasher() { CryptAcquireContextW(&provider_, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT); }
    ~EchoHasher() { if (provider_) CryptReleaseContext(provider_, 0); }
    EchoHasher(const EchoHasher&) = delete;
    EchoHasher& operator=(const EchoHasher&) = delete;

    std::optional<EchoDigest> operator()(const std::wstring& text) const {
        HCRYPTHASH hash{};
        if (!provider_ || !CryptCreateHash(provider_, CALG_SHA_256, 0, 0, &hash)) return std::nullopt;
        const struct Close { HCRYPTHASH handle; ~Close() { CryptDestroyHash(handle); } } close{hash};
        EchoDigest digest{};
        auto size = static_cast<DWORD>(digest.size());
        if (!CryptHashData(hash, reinterpret_cast<const BYTE*>(text.c_str()),
                static_cast<DWORD>(text.size() * sizeof(wchar_t)), 0) ||
            !CryptGetHashParam(hash, HP_HASHVAL, digest.data(), &size, 0) || size != digest.size()) return std::nullopt;
        return digest;
    }

private:
    HCRYPTPROV provider_{};
};

struct EchoValue {
    EchoDigest digest;
    bool eligible;
    bool confirmed{};
};

struct EchoField {
    json::JsonObject locator;
    Clock::time_point touchedAt;
    Clock::time_point editedAt{};
    std::optional<EchoDigest> baseline;
    std::optional<EchoDigest> settled;
};

using EchoFields = std::map<std::wstring, EchoField>;
using EchoValues = std::map<std::wstring, EchoValue>;

struct EchoCandidate {
    EchoDigest value;
    json::JsonObject field;
    bool changed;
};

using EchoCandidates = std::vector<EchoCandidate>;

std::optional<json::JsonObject> matchedEcho(const EchoHasher& hash, const EchoCandidates& candidates,
                                           const std::wstring& result) {
    if (candidates.empty() || result.size() < 4 || result.size() > 256) return std::nullopt;
    const auto observed = hash(result);
    if (!observed) return std::nullopt;
    const EchoCandidate* match{};
    for (const auto& field : candidates) {
        if (field.value != *observed) continue;
        if (match || !field.changed) return std::nullopt;
        match = &field;
    }
    return match ? std::optional{match->field} : std::nullopt;
}

struct TextState {
    size_t nameHash;
    std::optional<size_t> valueHash;
    std::wstring_view status;
    std::optional<json::JsonObject> field;
};

using TextStates = std::map<std::wstring, TextState>;

struct ControlStates {
    TextStates text;
    desktop_skill::SelectionStates selection;
    EchoValues fields;
};

struct ControlSample {
    ControlStates states;
    Clock::time_point completedAt{};
};

struct ControlHistory {
    ControlSample previous;
    ControlSample latest;
};

const ControlSample& sampleBefore(const ControlHistory& history, Clock::time_point pressedAt) {
    // A UIA query may outlast a press while the hook queues the click.
    return history.latest.completedAt < pressedAt ? history.latest : history.previous;
}

void confirmFields(EchoFields& fields, const ControlSample& previous, ControlStates& observed) {
    for (auto& [id, value] : observed.fields) {
        auto& field = fields.at(id);
        const auto prior = previous.states.fields.find(id);
        if (field.editedAt == Clock::time_point{} || previous.completedAt <= field.editedAt ||
            prior == previous.states.fields.end() || prior->second.digest != value.digest) continue;
        value.confirmed = true;
        if (!field.settled && field.baseline && *field.baseline != value.digest) field.settled = value.digest;
    }
}

EchoCandidates echoCandidates(const EchoFields& fields, const ControlSample& before, Clock::time_point pressedAt) {
    EchoCandidates candidates;
    for (const auto& [id, field] : fields) {
        if (field.editedAt == Clock::time_point{} || pressedAt - field.editedAt > 30s) continue;
        const auto observed = before.states.fields.find(id);
        if (!field.baseline || observed == before.states.fields.end() || !observed->second.confirmed ||
            before.completedAt <= field.editedAt) return {};
        const auto& value = observed->second;
        if (value.eligible) candidates.push_back({value.digest, field.locator, field.settled == value.digest});
    }
    return candidates;
}

std::wstring_view allowedStatus(std::wstring_view text) {
    static constexpr std::wstring_view statuses[] = {
        L"已保存", L"保存成功", L"已提交", L"提交成功", L"已登记", L"登记成功", L"已完成", L"操作成功",
        L"Saved", L"Submitted", L"Completed", L"Success", L"Record saved",
    };
    const auto found = std::ranges::find(statuses, text);
    return found == std::end(statuses) ? std::wstring_view{} : *found;
}

ControlStates observeControls(HWND window, const WindowIdentity& identity, bool allowOwned, bool includeSelection,
                              const EchoHasher& hash, const EchoFields& fields, const EchoCandidates& candidates = {}) {
    ControlStates states;
    try {
        ScopedUia ui(identity.processId, window, {identity.image, identity.className}, allowOwned);
        const auto root = ui.window();
        if (includeSelection) states.selection = desktop_skill::readSelectionStates(ui, root, identity.processId);
        for (const auto& entry : fields) {
            const auto& id = entry.first;
            try {
                const auto value = desktop_skill::readEditText(ui, root, id);
                if (const auto fingerprint = hash(value)) {
                    const bool eligible = std::ranges::count_if(value, [](wchar_t c) { return !std::iswspace(c); }) >= 4;
                    states.fields.emplace(id, EchoValue{*fingerprint, eligible});
                }
            } catch (const AutomationError&) {
            }
        }
        for (const auto& element : ui.enumerate(root, Control::text)) {
            if (states.text.size() >= 24) break;
            try {
                if (!ScopedUia::visible(element) || ScopedUia::sensitive(element)) continue;
                const auto selector = ui.describe(root, element, Control::text);
                if (selector && !selector->automationId.empty()) {
                    TextState snapshot{std::hash<std::wstring>{}(ScopedUia::name(element)), {}, {}, {}};
                    try {
                        const auto value = desktop_skill::readStatusText(element);
                        snapshot.valueHash = std::hash<std::wstring>{}(value);
                        snapshot.status = allowedStatus(value);
                        if (snapshot.status.empty()) snapshot.field = matchedEcho(hash, candidates, value);
                    } catch (const AutomationError&) {
                        // Keep the manual locator even if the replay readback is unavailable.
                    }
                    states.text.emplace(selector->automationId, snapshot);
                }
            } catch (const AutomationError&) {
            }
        }
    } catch (const AutomationError&) {
    }
    return states;
}

struct TextChange {
    json::JsonObject locator;
    std::wstring_view status;
    bool readbackChanged;
    std::optional<json::JsonObject> field;
};

std::optional<TextChange> changedText(const TextStates& before, const TextStates& after) {
    const std::wstring* changed{};
    std::wstring_view status;
    bool readbackChanged{};
    std::optional<json::JsonObject> field;
    for (const auto& [key, value] : after) {
        const auto initial = before.find(key);
        if (initial == before.end()) continue;
        const bool readableChange = initial->second.valueHash && value.valueHash && initial->second.valueHash != value.valueHash;
        if (initial->second.nameHash == value.nameHash && !readableChange) continue;
        if (changed) return std::nullopt;
        changed = &key;
        status = readableChange ? value.status : std::wstring_view{};
        readbackChanged = readableChange;
        if (readableChange) field = value.field;
    }
    if (!changed) return std::nullopt;
    json::JsonObject result;
    json::put(result, L"kind", L"uia");
    json::put(result, L"controlType", L"Text");
    json::put(result, L"automationId", *changed);
    return TextChange{result, status, readbackChanged, field};
}

struct PendingClick {
    HWND window;
    json::JsonObject message;
    ControlStates before;
    Clock::time_point due;
    bool recommend;
    EchoCandidates echoes;
};

enum class ClickFlush { plain, observe, settled };

bool recordSelection(const ControlStates& before, const ControlStates& after, json::JsonObject& event) {
    const auto target = event.GetNamedObject(L"locator");
    const std::wstring key(target.Stringify());
    const auto initial = before.selection.find(key);
    const auto observed = after.selection.find(key);
    if (initial == before.selection.end() || observed == after.selection.end() || initial->second == observed->second) {
        return false;
    }
    auto verifier = json::JsonObject::Parse(target.Stringify());
    json::put(verifier, L"readMode", L"selectionState");
    json::JsonObject evidence;
    evidence.Insert(L"locator", verifier);
    json::put(evidence, L"state", observed->second ? L"selected" : L"unselected");
    event.Insert(L"selectionEvidence", evidence);
    return true;
}

} // namespace

void skillDesktopAction(const Request& request) {
    auto reply = Output::event(L"skillActionResult", request.id);
    desktop_skill::Result result{L"blocked", {}, L"invalidActionContract"};
    const auto& body = request.body;
    std::wstring action;
    try {
        json::fields(body, {L"schemaVersion", L"requestId", L"command", L"target", L"action", L"locator", L"value", L"keys",
                            L"mode", L"approved"});
        const auto mode = json::string(body, L"mode");
        action = json::string(body, L"action");
        if (mode != L"foreground" && mode != L"background") throw json::Invalid("invalidMode");
        if (action != L"fill" && action != L"read" && action != L"click" && action != L"hover" &&
            action != L"keys" && action != L"copy" && action != L"paste" && action != L"wait") {
            throw json::Invalid("invalidAction");
        }
        const auto target = desktop_skill::parseTarget(body.GetNamedObject(L"target"));
        if (body.HasKey(L"keys") && (action != L"keys" || body.HasKey(L"value"))) throw json::Invalid("invalidKeys");
        const auto field = action == L"keys" && body.HasKey(L"keys") ? L"keys" : L"value";
        const bool approved = body.GetNamedBoolean(L"approved", false);
        result = desktop_skill::execute(target, action, body.GetNamedValue(L"locator"),
            body.HasKey(field) ? body.GetNamedValue(field) : json::IJsonValue{nullptr}, mode == L"foreground", approved);
    } catch (const json::Invalid&) {
    } catch (const winrt::hresult_error&) {
    } catch (const std::exception&) {
        result = {L"unknown", {}, L"operationInterrupted"};
    }
    json::put(reply, L"status", result.status);
    if (!result.reason.empty()) json::put(reply, L"reason", result.reason);
    if (result.status == L"ok" && (!result.value.empty() || action == L"read" || action == L"copy")) {
        json::put(reply, L"value", result.value);
    }
    Output::send(reply);
}

void recordSkillDesktop(InputChannel& input, const Request& request) {
    const auto& body = request.body;
    json::fields(body, {L"schemaVersion", L"requestId", L"command", L"windows", L"mouseMode"});
    const auto windows = body.GetNamedArray(L"windows");
    if (!windows.Size() || windows.Size() > 12) throw json::Invalid("invalidRecordingWindows");
    const auto mouseMode = body.GetNamedString(L"mouseMode", L"auto");
    if (mouseMode != L"auto" && mouseMode != L"poll") throw json::Invalid("invalidMouseMode");
    std::map<HWND, Target> allowed;
    const auto recorderIntegrity = processIntegrityLevel(GetCurrentProcessId());
    unsigned higherIntegrityTargets{};
    for (const auto& window : windows) {
        auto target = desktop_skill::parseTarget(window.GetObject(), true);
        // The caption can change during normal navigation. Bind the session to the selected HWND and process instead.
        target.title.clear();
        const auto identity = desktop_skill::verifyTarget(target.window, target);
        if (!identity) throw json::Invalid("targetNotFound");
        target.processId = identity->processId;
        if (const auto targetIntegrity = processIntegrityLevel(target.processId);
            recorderIntegrity && targetIntegrity && *targetIntegrity > *recorderIntegrity) ++higherIntegrityTargets;
        if (!allowed.emplace(target.window, std::move(target)).second) throw json::Invalid("duplicateTarget");
    }

    GestureListener listener(allowed, mouseMode == L"poll");
    auto ready = Output::event(L"skillRecordingReady", request.id);
    json::put(ready, L"higherIntegrityTargets", static_cast<double>(higherIntegrityTargets));
    Output::send(ready);
    const auto deadline = Clock::now() + 15min;
    std::optional<Gesture> pendingHover;
    std::optional<PendingClick> pendingClick;
    std::optional<std::pair<HWND, HWND>> previousEdit;
    Clock::time_point hoverAt{};
    Clock::time_point sampleAt{};
    std::map<HWND, ControlHistory> observed;
    HWND observedForeground{};
    Clock::time_point invalidatedAt{};
    const EchoHasher echoHash;
    EchoFields echoFields;
    bool echoOverflow{};
    unsigned unresolved{};
    unsigned emitted{};
    unsigned coordinateClicks{};
    unsigned hostedClicks{};
    unsigned hostedUnresolved{};
    const auto finish = [&](std::wstring_view requestId, std::wstring_view reason = {}) {
        auto event = Output::event(L"skillRecordingStopped", std::wstring(requestId));
        if (!reason.empty()) json::put(event, L"reason", std::wstring(reason));
        json::JsonObject stats;
        json::put(stats, L"pointerDown", static_cast<double>(listener.pointerDown()));
        json::put(stats, L"keyboardDown", static_cast<double>(listener.keyboardDown()));
        json::put(stats, L"gestures", static_cast<double>(listener.queuedActions()));
        json::put(stats, L"unresolved", static_cast<double>(unresolved));
        json::put(stats, L"coordinateClicks", static_cast<double>(coordinateClicks));
        json::put(stats, L"hostedClicks", static_cast<double>(hostedClicks));
        json::put(stats, L"hostedUnresolved", static_cast<double>(hostedUnresolved));
        json::put(stats, L"events", static_cast<double>(emitted));
        json::put(stats, L"hookPointerDown", static_cast<double>(listener.hookPointerDown()));
        json::put(stats, L"polledPointerDown", static_cast<double>(listener.polledPointerDown()));
        json::put(stats, L"outsidePointerDown", static_cast<double>(listener.outsidePointerDown()));
        json::put(stats, L"hookKeyboardDown", static_cast<double>(listener.hookKeyboardDown()));
        json::put(stats, L"hostedKeyboardDown", static_cast<double>(listener.hostedKeyboardDown()));
        json::put(stats, L"higherIntegrityTargets", static_cast<double>(higherIntegrityTargets));
        json::put(stats, L"inputDesktop", inputDesktopStatus());
        stats.Insert(L"mouseHook", json::JsonValue::CreateBooleanValue(listener.hasMouseHook()));
        stats.Insert(L"keyboardHook", json::JsonValue::CreateBooleanValue(listener.hasKeyboardHook()));
        stats.Insert(L"mousePolling", json::JsonValue::CreateBooleanValue(listener.hasMousePolling()));
        event.Insert(L"stats", stats);
        Output::send(event);
    };
    const auto flushClick = [&](ClickFlush mode) {
        if (!pendingClick) return;
        const auto window = pendingClick->window;
        if (mode != ClickFlush::plain && GetForegroundWindow() == window) {
            if (const auto anchor = recordingAnchor(window, allowed)) {
                if (const auto identity = recordingIdentity(window, *anchor)) {
                    const bool settled = mode == ClickFlush::settled && pendingClick->recommend;
                    const auto after = observeControls(window, *identity, anchor->window != window,
                        settled && !pendingClick->before.selection.empty(), echoHash, {},
                        settled ? pendingClick->echoes : EchoCandidates{});
                    const bool recommend = settled && GetForegroundWindow() == window;
                    const bool selection = recommend && recordSelection(pendingClick->before, after, pendingClick->message);
                    if (const auto observation = changedText(pendingClick->before.text, after.text)) {
                        pendingClick->message.Insert(L"verifyLocator", observation->locator);
                        if (recommend && !selection && observation->readbackChanged) {
                            json::JsonObject evidence;
                            evidence.Insert(L"locator", observation->locator);
                            if (!observation->status.empty()) {
                                json::put(evidence, L"kind", L"status");
                                json::put(evidence, L"text", std::wstring(observation->status));
                            } else if (observation->field) {
                                json::put(evidence, L"kind", L"field");
                                evidence.Insert(L"fieldLocator", *observation->field);
                                evidence.Insert(L"contains", json::JsonValue::CreateBooleanValue(false));
                            } else {
                                json::put(evidence, L"kind", L"changed");
                            }
                            pendingClick->message.Insert(L"resultEvidence", evidence);
                        }
                    }
                }
            }
        }
        Output::send(pendingClick->message);
        ++emitted;
        pendingClick.reset();
    };
    const auto emit = [&](const Gesture& gesture) {
        const auto since = invalidatedAt;
        if (gesture.type != GestureType::move) invalidatedAt = Clock::now();
        if (gesture.type == GestureType::move && GetForegroundWindow() != gesture.window) return;
        auto anchor = recordingAnchor(gesture.window, allowed);
        auto identity = anchor ? recordingIdentity(gesture.window, *anchor) : std::nullopt;
        const bool changedPopup = gesture.popupIdentity && identity &&
            (gesture.popupIdentity->className != identity->className || gesture.popupIdentity->title != identity->title);
        const bool live = identity && !changedPopup;
        if (!live && gesture.popupIdentity) {
            identity.reset();
            anchor = nullptr;
            const auto selected = allowed.find(gesture.anchorWindow);
            if (selected != allowed.end() && desktop_skill::verifyTarget(selected->first, selected->second)) {
                anchor = &selected->second;
                identity = gesture.popupIdentity;
            }
        }
        if (!identity) {
            if (gesture.type != GestureType::move) ++unresolved;
            return;
        }
        const bool owned = gesture.window != anchor->window;
        const bool pointer = gesture.type == GestureType::click || gesture.type == GestureType::move;
        const bool hostedInput = gesture.type == GestureType::click && gesture.receiverPid != anchor->processId;
        std::wstring label;
        auto locator = live && !hostedInput && gesture.mouseButton == L"left" ?
            desktop_skill::controlAt(gesture.window, identity->processId, pointer ? &gesture.point : nullptr,
            gesture.type == GestureType::edit || gesture.type == GestureType::paste, label, gesture.child, owned) : std::nullopt;
        if (!locator && gesture.type == GestureType::click) {
            locator = pointLocator(gesture);
            label = L"窗口内容点击（坐标）";
            if (locator && hostedInput) {
                const auto receiver = identifyHostedSurface(gesture.child, gesture.window);
                if (!receiver || receiver->processId != gesture.receiverPid) {
                    ++hostedUnresolved;
                    locator.reset();
                } else {
                    json::put(*locator, L"kind", L"hostedPoint");
                    json::put(*locator, L"receiverClass", receiver->className);
                    json::put(*locator, L"receiverImage", receiver->image);
                    label = L"嵌入控件点击（坐标）";
                    ++hostedClicks;
                }
            }
            if (locator) ++coordinateClicks;
        }
        if (!locator) {
            if (gesture.type != GestureType::move) ++unresolved;
            return;
        }
        if (gesture.type == GestureType::move && locator->GetNamedString(L"controlType", L"") != L"Button") return;
        const auto edit = std::pair{gesture.window, gesture.child};
        const bool sameEdit = gesture.type == GestureType::edit && previousEdit == edit;
        if (!echoOverflow && gesture.window == observedForeground && GetForegroundWindow() == gesture.window &&
            locator->GetNamedString(L"kind", L"") == L"uia" && locator->GetNamedString(L"controlType", L"") == L"Edit" &&
            (gesture.type == GestureType::edit || gesture.type == GestureType::click)) {
            const std::wstring id(locator->GetNamedString(L"automationId", L""));
            if (!echoFields.contains(id) && echoFields.size() == 8) {
                echoOverflow = true;
                echoFields.clear();
            } else {
                const auto now = Clock::now();
                auto& field = echoFields.try_emplace(id, EchoField{*locator, now, {}, {}, {}}).first->second;
                field.touchedAt = now;
                if (gesture.type == GestureType::edit) {
                    if (!sameEdit) {
                        field.baseline.reset();
                        const auto& before = sampleBefore(observed[gesture.window], gesture.pressedAt);
                        if (before.completedAt < gesture.pressedAt) {
                            const auto baseline = before.states.fields.find(id);
                            if (baseline != before.states.fields.end()) field.baseline = baseline->second.digest;
                        }
                    }
                    field.editedAt = gesture.pressedAt;
                    field.settled.reset();
                }
            }
        }
        if (sameEdit) return;
        previousEdit = gesture.type == GestureType::edit ? std::optional{edit} : std::nullopt;
        auto message = Output::event(L"skillRecorded", request.id);
        json::put(message, L"eventTime", static_cast<double>(gesture.time));
        message.Insert(L"target", desktop_skill::describeTarget(*identity, owned ? anchor->className : std::wstring_view{}));
        message.Insert(L"locator", *locator);
        json::put(message, L"label", label);
        switch (gesture.type) {
        case GestureType::click:
            json::put(message, L"action", L"click");
            if (locator->GetNamedString(L"kind") == L"point" || locator->GetNamedString(L"kind") == L"hostedPoint" ||
                (locator->GetNamedString(L"controlType", L"") == L"Button" && desktop_skill::possibleSubmitLabel(label))) {
                message.Insert(L"submitCandidate", json::JsonValue::CreateBooleanValue(true));
            }
            {
                const auto& history = observed[gesture.window];
                const auto& before = sampleBefore(history, gesture.pressedAt);
                const bool recommend = gesture.window == observedForeground &&
                    since < before.completedAt && before.completedAt < gesture.pressedAt;
                pendingClick = PendingClick{gesture.window, message, recommend ? before.states : history.latest.states,
                                            Clock::now() + 350ms, recommend,
                                            recommend ? echoCandidates(echoFields, before, gesture.pressedAt) : EchoCandidates{}};
            }
            return;
        case GestureType::move: json::put(message, L"action", L"hover"); break;
        case GestureType::edit: json::put(message, L"action", L"fill"); break;
        case GestureType::copy: json::put(message, L"action", L"copy"); break;
        case GestureType::paste: json::put(message, L"action", L"paste"); break;
        case GestureType::keys: {
            json::put(message, L"action", L"keys");
            std::wstring chord;
            if (gesture.ctrl) chord += L"Ctrl+";
            if (gesture.shift) chord += L"Shift+";
            if (gesture.alt) chord += L"Alt+";
            const auto key = keyName(gesture.key);
            chord += key.empty() ? std::wstring(1, static_cast<wchar_t>(gesture.key)) : key;
            const auto type = locator->GetNamedString(L"controlType", L"");
            if (gesture.key == VK_RETURN || gesture.alt || (gesture.key == VK_SPACE && (type == L"Button" || type == L"CheckBox")) ||
                ((gesture.key == VK_DELETE || gesture.key == VK_BACK) && type != L"Edit") ||
                (gesture.ctrl && (gesture.key == L'S' || gesture.key == L'P' || gesture.key == L'X'))) {
                message.Insert(L"submitCandidate", json::JsonValue::CreateBooleanValue(true));
            }
            json::JsonArray keys;
            keys.Append(json::JsonValue::CreateStringValue(chord));
            message.Insert(L"keys", keys);
            break;
        }
        }
        Output::send(message);
        ++emitted;
    };

    try {
        while (Clock::now() < deadline) {
            std::optional<Request> stop;
            if (const auto line = input.takeUntil(Clock::now() + 15ms)) {
                if (const auto next = Request::read(*line)) {
                    if (next->command == L"stopSkillRecording") {
                        json::fields(next->body, {L"schemaVersion", L"requestId", L"command"});
                        stop = next;
                    } else {
                        Output::reject(next->id, "busy");
                    }
                }
            } else if (input.disconnected()) {
                return;
            }
            for (const auto& gesture : listener.take()) {
                if (gesture.type == GestureType::move) {
                    pendingHover = gesture;
                    hoverAt = Clock::now() + 650ms;
                } else {
                    pendingHover.reset();
                    flushClick(ClickFlush::observe);
                    emit(gesture);
                }
            }
            if (stop) {
                flushClick(ClickFlush::observe);
                finish(stop->id);
                return;
            }
            if (pendingClick && Clock::now() >= pendingClick->due) flushClick(ClickFlush::settled);
            if (pendingHover && Clock::now() >= hoverAt) {
                emit(*pendingHover);
                pendingHover.reset();
            }
            const auto active = GetForegroundWindow();
            if (active != observedForeground) {
                if (const auto lost = observed.find(observedForeground); lost != observed.end()) {
                    lost->second.previous.states.fields.clear();
                    lost->second.latest.states.fields.clear();
                }
                echoFields.clear();
                echoOverflow = false;
                observedForeground = active;
                invalidatedAt = Clock::now();
            }
            if (!pendingClick && Clock::now() >= sampleAt) {
                const auto now = Clock::now();
                std::erase_if(echoFields, [&](const auto& entry) { return now - entry.second.touchedAt > 30s; });
                if (const auto anchor = recordingAnchor(active, allowed)) {
                    if (const auto identity = recordingIdentity(active, *anchor)) {
                        auto states = observeControls(active, *identity, anchor->window != active, true, echoHash, echoFields);
                        auto& history = observed[active];
                        confirmFields(echoFields, history.latest, states);
                        history.previous = std::move(history.latest);
                        history.latest = {std::move(states), GetForegroundWindow() == active ? Clock::now() : Clock::time_point{}};
                    }
                }
                sampleAt = Clock::now() + 150ms;
            }
        }
        flushClick(ClickFlush::plain);
        finish(request.id, L"recordingTimedOut");
    } catch (const AutomationError& error) {
        flushClick(ClickFlush::plain);
        finish(request.id, std::wstring(winrt::to_hstring(error.what())));
    }
}

} // namespace lingxi
