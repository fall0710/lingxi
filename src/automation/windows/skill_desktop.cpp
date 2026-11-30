#include "automation/windows/skill_desktop.hpp"

#include <OleAuto.h>
#include <array>
#include <atomic>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <future>
#include <limits>
#include <thread>

namespace lingxi::desktop_skill {
namespace {

using namespace std::chrono_literals;
using Microsoft::WRL::ComPtr;

constexpr std::array controlTypes{
    std::pair{L"Edit", Control::edit}, std::pair{L"Button", Control::button},
    std::pair{L"Text", Control::text}, std::pair{L"List", Control::list},
    std::pair{L"CheckBox", Control::checkbox}, std::pair{L"ListItem", Control::listItem},
};

constexpr std::array nativeTypes{UIA_EditControlTypeId, UIA_ButtonControlTypeId, UIA_TextControlTypeId,
    UIA_ListControlTypeId, UIA_CheckBoxControlTypeId, UIA_ListItemControlTypeId};

constexpr std::array selectionTypes{
    std::pair{L"RadioButton", UIA_RadioButtonControlTypeId}, std::pair{L"TabItem", UIA_TabItemControlTypeId},
    std::pair{L"TreeItem", UIA_TreeItemControlTypeId},
};

struct Pointer {
    HWND window{};
    POINT screen{};
    std::optional<WindowIdentity> hosted;
    UINT down{WM_LBUTTONDOWN};
    UINT up{WM_LBUTTONUP};
    WPARAM buttons{MK_LBUTTON};
};

struct DeviceCoordinates {
    const DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ~DeviceCoordinates() { if (previous) SetThreadDpiAwarenessContext(previous); }
};

struct FoundWindow {
    const Target& target;
    HWND window{};
    DWORD pid{};
    bool ambiguous{};
};

struct Selector {
    Locator locator;
    CONTROLTYPEID type{};
    bool selectionState{};
};

BOOL CALLBACK findWindow(HWND window, LPARAM context) {
    auto& result = *reinterpret_cast<FoundWindow*>(context);
    if (const auto identity = verifyTarget(window, result.target)) {
        if (result.window) {
            result.ambiguous = true;
            return FALSE;
        }
        result.window = window;
        result.pid = identity->processId;
    }
    return TRUE;
}

FoundWindow bind(const Target& target) {
    FoundWindow result{target};
    if (target.window) {
        if (const auto identity = verifyTarget(target.window, target)) {
            result.window = target.window;
            result.pid = identity->processId;
        }
    } else {
        EnumWindows(findWindow, reinterpret_cast<LPARAM>(&result));
    }
    if (result.ambiguous) throw AutomationError("ambiguousTarget");
    if (!result.window) throw AutomationError("targetNotFound");
    return result;
}

bool inWindow(HWND child, HWND root, DWORD processId) {
    DWORD actual{};
    return child && GetAncestor(child, GA_ROOT) == root && GetWindowThreadProcessId(child, &actual) &&
           actual == processId;
}

void ready(const FoundWindow& bound, bool foreground) {
    const auto identity = verifyTarget(bound.window, bound.target);
    if (!identity || identity->processId != bound.pid) throw AutomationError("targetChanged");
    const auto popup = GetLastActivePopup(bound.window);
    if (IsIconic(bound.window) || !IsWindowEnabled(bound.window) ||
        (popup && popup != bound.window && IsWindowVisible(popup))) throw AutomationError("targetNotReady");
    if (foreground && GetForegroundWindow() != bound.window) throw AutomationError("targetNotForeground");
}

std::wstring takeText(BSTR raw) {
    struct Release { BSTR value; ~Release() { SysFreeString(value); } } release{raw};
    if (!raw) return {};
    if (SysStringLen(raw) > 8192) throw AutomationError("valueTooLarge");
    return std::wstring(raw, SysStringLen(raw));
}

std::optional<bool> selectionState(const Element& element) {
    ComPtr<IUIAutomationTogglePattern> toggle;
    if (SUCCEEDED(element->GetCurrentPatternAs(UIA_TogglePatternId, IID_PPV_ARGS(toggle.GetAddressOf()))) && toggle) {
        ToggleState state{};
        if (FAILED(toggle->get_CurrentToggleState(&state)) || (state != ToggleState_On && state != ToggleState_Off)) {
            return std::nullopt;
        }
        return state == ToggleState_On;
    }
    ComPtr<IUIAutomationSelectionItemPattern> item;
    BOOL selected{};
    if (SUCCEEDED(element->GetCurrentPatternAs(UIA_SelectionItemPatternId, IID_PPV_ARGS(item.GetAddressOf()))) && item &&
        SUCCEEDED(item->get_CurrentIsSelected(&selected))) return selected != FALSE;
    return std::nullopt;
}

std::wstring readValue(const Element& element, const Selector& selector) {
    if (ScopedUia::sensitive(element)) throw AutomationError("sensitiveField");
    if (selector.selectionState) {
        const auto state = selectionState(element);
        if (!state) throw AutomationError("selectionStateUnavailable");
        return *state ? L"selected" : L"unselected";
    }
    ComPtr<IUIAutomationValuePattern> pattern;
    BSTR raw{};
    const bool valueControl = selector.locator.control == Control::edit || selector.type != 0;
    if (SUCCEEDED(element->GetCurrentPatternAs(UIA_ValuePatternId, IID_PPV_ARGS(pattern.GetAddressOf()))) && pattern &&
        SUCCEEDED(pattern->get_CurrentValue(&raw)) && (valueControl || SysStringLen(raw))) return takeText(raw);
    SysFreeString(raw);
    raw = nullptr;
    ComPtr<IUIAutomationLegacyIAccessiblePattern> legacy;
    if (SUCCEEDED(element->GetCurrentPatternAs(UIA_LegacyIAccessiblePatternId, IID_PPV_ARGS(legacy.GetAddressOf()))) && legacy &&
        SUCCEEDED(legacy->get_CurrentValue(&raw)) && (valueControl || SysStringLen(raw))) return takeText(raw);
    SysFreeString(raw);
    if (selector.locator.control == Control::edit || selector.type != 0) {
        throw AutomationError("valueUnavailable");
    }
    auto result = ScopedUia::name(element);
    if (result.size() > 8192) throw AutomationError("valueTooLarge");
    return result;
}

Selector parseLocator(const json::JsonObject& object) {
    json::fields(object, {L"kind", L"controlType", L"automationId", L"name", L"readMode"});
    const auto type = json::string(object, L"controlType");
    const auto match = std::ranges::find_if(controlTypes, [&type](const auto& item) { return type == item.first; });
    if (!object.HasKey(L"automationId") && !object.HasKey(L"name")) {
        throw json::Invalid("invalidLocator");
    }
    const auto choice = std::ranges::find_if(selectionTypes, [&type](const auto& item) { return type == item.first; });
    const CONTROLTYPEID extended = choice != selectionTypes.end() ? choice->second : type == L"DataItem" ? UIA_DataItemControlTypeId :
        type == L"DataGrid" ? UIA_DataGridControlTypeId : type == L"Table" ? UIA_TableControlTypeId : 0;
    if (match == controlTypes.end() && !extended) throw json::Invalid("invalidLocator");
    const bool selection = object.HasKey(L"readMode");
    if (selection && json::string(object, L"readMode", 32) != L"selectionState") throw json::Invalid("invalidLocator");
    return {{object.HasKey(L"automationId") ? json::string(object, L"automationId", 256) : std::wstring{},
        extended ? Control::text : match->second,
        object.HasKey(L"name") ? json::string(object, L"name", 256) : std::wstring{}}, extended, selection};
}

ComPtr<IUIAutomation> automationClient() {
    ComPtr<IUIAutomation> automation;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(automation.GetAddressOf())))) {
        throw AutomationError("uiaInitializationFailed");
    }
    return automation;
}

Element locateExtended(const Element& root, const Selector& selector, DWORD pid) {
    const auto automation = automationClient();
    const bool byId = !selector.locator.automationId.empty();
    const auto& label = byId ? selector.locator.automationId : selector.locator.name;
    VARIANT type{};
    type.vt = VT_I4;
    type.lVal = selector.type;
    VARIANT property{};
    property.vt = VT_BSTR;
    property.bstrVal = SysAllocString(label.c_str());
    struct Release { VARIANT& value; ~Release() { VariantClear(&value); } } release{property};
    ComPtr<IUIAutomationCondition> byType, byLabel, combined;
    if (!property.bstrVal || FAILED(automation->CreatePropertyCondition(UIA_ControlTypePropertyId, type, &byType)) ||
        FAILED(automation->CreatePropertyCondition(byId ? UIA_AutomationIdPropertyId : UIA_NamePropertyId,
            property, &byLabel)) || FAILED(automation->CreateAndCondition(byType.Get(), byLabel.Get(), &combined))) {
        throw AutomationError("selectorUnavailable");
    }
    ComPtr<IUIAutomationElementArray> matches;
    int count{};
    if (FAILED(root->FindAll(TreeScope_Descendants, combined.Get(), &matches)) || !matches ||
        FAILED(matches->get_Length(&count)) || count != 1) throw AutomationError(count > 1 ? "ambiguousControl" : "controlNotFound", count == 0);
    Element element;
    int actual{};
    if (FAILED(matches->GetElement(0, &element)) || !element || FAILED(element->get_CurrentProcessId(&actual)) ||
        static_cast<DWORD>(actual) != pid) throw AutomationError("controlOutsideTarget");
    return element;
}

Element verifyElement(Element element, const Selector& selector) {
    const auto& name = selector.locator.name;
    if (!name.empty() && ScopedUia::name(element) != name) throw AutomationError("controlChanged");
    if (!ScopedUia::visible(element)) throw AutomationError("controlNotVisible");
    if (ScopedUia::sensitive(element)) throw AutomationError("sensitiveField");
    return element;
}

Element locate(ScopedUia& ui, const Selector& selector, DWORD pid) {
    const auto root = ui.window();
    auto element = selector.type ? locateExtended(root, selector, pid) : ui.locate(root, selector.locator);
    return verifyElement(std::move(element), selector);
}

std::optional<json::JsonObject> describeControl(IUIAutomation& automation, ScopedUia& ui, const Element& owner,
    const Element& element, DWORD pid, CONTROLTYPEID type, std::wstring& label) {
    const auto known = std::ranges::find(nativeTypes, type);
    std::wstring_view typeName;
    std::optional<Locator> locator;
    if (known != nativeTypes.end()) {
        const auto& [name, control] = controlTypes[known - nativeTypes.begin()];
        typeName = name;
        locator = ui.describe(owner, element, control);
    } else {
        const auto choice = std::ranges::find_if(selectionTypes, [type](const auto& entry) { return entry.second == type; });
        if (choice == selectionTypes.end()) return std::nullopt;
        typeName = choice->first;
        BSTR id{};
        if (FAILED(element->get_CurrentAutomationId(&id))) {
            SysFreeString(id);
            return std::nullopt;
        }
        const auto automationId = takeText(id);
        const auto name = ScopedUia::name(element);
        const auto verify = [&](const Locator& candidate) {
            try {
                const auto resolved = locateExtended(owner, {candidate, type}, pid);
                BOOL same{};
                return SUCCEEDED(automation.CompareElements(element.Get(), resolved.Get(), &same)) && same;
            } catch (const AutomationError&) {
                return false;
            }
        };
        if (!automationId.empty() && automationId.size() <= 256 && verify({automationId, Control::text})) {
            locator = Locator{automationId, Control::text};
        } else if (!name.empty() && name.size() <= 256 && verify({{}, Control::text, name})) {
            locator = Locator{{}, Control::text, name};
        }
    }
    if (!locator || (type == UIA_EditControlTypeId && locator->automationId.empty())) return std::nullopt;
    json::JsonObject result;
    json::put(result, L"kind", L"uia");
    json::put(result, L"controlType", std::wstring(typeName));
    if (!locator->automationId.empty()) json::put(result, L"automationId", locator->automationId);
    if (type == UIA_EditControlTypeId) {
        label = L"Edit #" + locator->automationId;
    } else {
        label = ScopedUia::name(element);
        if (label.size() > 256) return std::nullopt;
        if (!label.empty()) json::put(result, L"name", label);
    }
    return result;
}

Element focusedCell(const FoundWindow& bound) {
    ready(bound, true);
    ScopedUia ui(bound.pid, bound.window, {bound.target.image, bound.target.className}, !bound.target.ownerClassName.empty());
    const auto root = ui.window();
    const auto automation = automationClient();
    Element cell;
    int actual{};
    CONTROLTYPEID type{};
    if (FAILED(automation->GetFocusedElement(&cell)) || !cell || FAILED(cell->get_CurrentProcessId(&actual)) ||
        static_cast<DWORD>(actual) != bound.pid || FAILED(cell->get_CurrentControlType(&type))) throw AutomationError("cellUnavailable");
    if (type != UIA_DataItemControlTypeId) {
        ComPtr<IUIAutomationGridItemPattern> item;
        if (FAILED(cell->GetCurrentPatternAs(UIA_GridItemPatternId, IID_PPV_ARGS(item.GetAddressOf()))) || !item) {
            throw AutomationError("cellUnavailable");
        }
    }
    ComPtr<IUIAutomationTreeWalker> walker;
    if (FAILED(automation->get_RawViewWalker(&walker)) || !walker) throw AutomationError("uiaTreeUnavailable");
    auto ancestor = cell;
    for (int depth = 0; ancestor && depth < 64; ++depth) {
        BOOL same{};
        if (SUCCEEDED(automation->CompareElements(root.Get(), ancestor.Get(), &same)) && same) {
            ready(bound, true);
            return verifyElement(std::move(cell), Selector{{{}, Control::text}, UIA_DataItemControlTypeId});
        }
        Element parent;
        if (FAILED(walker->GetParentElement(ancestor.Get(), &parent))) break;
        ancestor = std::move(parent);
    }
    throw AutomationError("controlOutsideTarget");
}

Element gridCell(ScopedUia& ui, const json::JsonObject& object, DWORD pid) {
    json::fields(object, {L"kind", L"controlType", L"automationId", L"name", L"row", L"column"});
    json::JsonObject grid;
    json::put(grid, L"kind", L"uia");
    json::put(grid, L"controlType", std::wstring(object.GetNamedString(L"controlType", L"DataGrid")));
    for (const auto name : {L"automationId", L"name"}) {
        if (object.HasKey(name)) grid.Insert(name, object.GetNamedValue(name));
    }
    const auto locator = parseLocator(grid);
    if (locator.type != UIA_DataGridControlTypeId && locator.type != UIA_TableControlTypeId) throw json::Invalid("invalidGridLocator");
    const auto element = locate(ui, locator, pid);
    ComPtr<IUIAutomationGridPattern> pattern;
    if (FAILED(element->GetCurrentPatternAs(UIA_GridPatternId, IID_PPV_ARGS(pattern.GetAddressOf()))) || !pattern) {
        throw AutomationError("gridUnavailable");
    }
    Element cell;
    const auto row = json::integer(object, L"row", 0, 1048575);
    const auto column = json::integer(object, L"column", 0, 16383);
    int actual{};
    if (FAILED(pattern->GetItem(row, column, &cell)) || !cell || FAILED(cell->get_CurrentProcessId(&actual)) ||
        static_cast<DWORD>(actual) != pid) throw AutomationError("cellUnavailable");
    ComPtr<IUIAutomationGridItemPattern> item;
    Element containingGrid;
    int actualRow{}, actualColumn{};
    BOOL same{};
    if (FAILED(cell->GetCurrentPatternAs(UIA_GridItemPatternId, IID_PPV_ARGS(item.GetAddressOf()))) || !item ||
        FAILED(item->get_CurrentRow(&actualRow)) || actualRow != row ||
        FAILED(item->get_CurrentColumn(&actualColumn)) || actualColumn != column ||
        FAILED(item->get_CurrentContainingGrid(&containingGrid)) || !containingGrid ||
        FAILED(automationClient()->CompareElements(element.Get(), containingGrid.Get(), &same)) || !same) {
        throw AutomationError("cellIdentityUnavailable");
    }
    return verifyElement(std::move(cell), Selector{{{}, Control::text}, UIA_DataItemControlTypeId});
}

std::optional<json::JsonObject> describeCell(const Element& element, const Element& root, DWORD pid, std::wstring& label) {
    ComPtr<IUIAutomationGridItemPattern> item;
    Element grid;
    int row{}, column{};
    CONTROLTYPEID type{};
    if (FAILED(element->GetCurrentPatternAs(UIA_GridItemPatternId, IID_PPV_ARGS(item.GetAddressOf()))) || !item ||
        FAILED(item->get_CurrentContainingGrid(&grid)) || !grid || FAILED(grid->get_CurrentControlType(&type)) ||
        (type != UIA_DataGridControlTypeId && type != UIA_TableControlTypeId) ||
        FAILED(item->get_CurrentRow(&row)) || row < 0 || row > 1048575 ||
        FAILED(item->get_CurrentColumn(&column)) || column < 0 || column > 16383 || ScopedUia::sensitive(grid)) return std::nullopt;
    BSTR raw{};
    if (FAILED(grid->get_CurrentAutomationId(&raw))) return std::nullopt;
    const auto id = takeText(raw);
    if (id.empty() || id.size() > 256) return std::nullopt;
    const auto selected = locateExtended(root, Selector{{id, Control::text}, type}, pid);
    BOOL same{};
    if (FAILED(automationClient()->CompareElements(grid.Get(), selected.Get(), &same)) || !same) return std::nullopt;
    json::JsonObject result;
    json::put(result, L"kind", L"grid");
    json::put(result, L"controlType", type == UIA_DataGridControlTypeId ? L"DataGrid" : L"Table");
    json::put(result, L"automationId", id);
    json::put(result, L"row", row);
    json::put(result, L"column", column);
    std::wstring address;
    for (int index = column + 1; index > 0; index = (index - 1) / 26) {
        address.insert(address.begin(), static_cast<wchar_t>(L'A' + (index - 1) % 26));
    }
    label = L"Cell " + address + std::to_wstring(row + 1);
    return result;
}

HWND nativeWindow(const Element& element, const FoundWindow& bound) {
    UIA_HWND handle{};
    if (!element || FAILED(element->get_CurrentNativeWindowHandle(&handle)) ||
        !inWindow(static_cast<HWND>(handle), bound.window, bound.pid)) return nullptr;
    return static_cast<HWND>(handle);
}

bool nativeEdit(HWND window) {
    wchar_t name[64]{};
    return window && GetClassNameW(window, name, static_cast<int>(std::size(name))) &&
        CompareStringOrdinal(name, -1, L"Edit", -1, TRUE) == CSTR_EQUAL;
}

std::optional<DWORD_PTR> send(HWND window, UINT message, WPARAM wparam = 0, LPARAM lparam = 0) {
    DWORD_PTR reply{};
    if (!SendMessageTimeoutW(window, message, wparam, lparam, SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT,
                            400, &reply)) return std::nullopt;
    return reply;
}

HWND deepChildAt(HWND root, POINT screen) {
    auto window = root;
    for (unsigned depth = 0; depth < 16; ++depth) {
        auto local = screen;
        if (!ScreenToClient(window, &local)) return nullptr;
        const auto child = ChildWindowFromPointEx(window, local, CWP_SKIPINVISIBLE | CWP_SKIPDISABLED | CWP_SKIPTRANSPARENT);
        if (!child || child == window) return window;
        window = child;
    }
    return nullptr;
}

HWND virtualChoiceReceiver(const Element& element, const FoundWindow& bound, POINT point) {
    const auto receiver = deepChildAt(bound.window, point);
    if (!inWindow(receiver, bound.window, bound.pid)) return nullptr;
    const auto automation = automationClient();
    ComPtr<IUIAutomationTreeWalker> walker;
    if (FAILED(automation->get_RawViewWalker(&walker)) || !walker) return nullptr;
    auto child = element;
    for (int depth = 0; depth < 16; ++depth) {
        Element parent;
        if (FAILED(walker->GetParentElement(child.Get(), &parent)) || !parent) return nullptr;
        if (const auto owner = nativeWindow(parent, bound)) {
            return receiver == owner || IsChild(owner, receiver) ? receiver : nullptr;
        }
        child = std::move(parent);
    }
    return nullptr;
}

bool sameReceiver(const WindowIdentity& identity, const WindowIdentity& expected) {
    return identity.processId == expected.processId && identity.className == expected.className &&
        CompareStringOrdinal(identity.image.c_str(), -1, expected.image.c_str(), -1, TRUE) == CSTR_EQUAL;
}

bool pointerInScope(const FoundWindow& bound, const Pointer& pointer) {
    if (!pointer.hosted) return inWindow(pointer.window, bound.window, bound.pid);
    const auto identity = identifyHostedSurface(pointer.window, bound.window);
    return identity && sameReceiver(*identity, *pointer.hosted) && deepChildAt(bound.window, pointer.screen) == pointer.window;
}

Pointer pointerAt(const FoundWindow& bound, const json::JsonObject& object, const Element& element) {
    const DeviceCoordinates physical;
    if (!physical.previous) throw AutomationError("coordinateModeUnavailable");
    Pointer pointer;
    auto& point = pointer.screen;
    auto& receiver = pointer.window;
    receiver = nativeWindow(element, bound);
    if (element) {
        RECT bounds{};
        if (FAILED(element->get_CurrentBoundingRectangle(&bounds)) || IsRectEmpty(&bounds)) {
            throw AutomationError("invalidControlBounds");
        }
        point = {bounds.left + (bounds.right - bounds.left) / 2, bounds.top + (bounds.bottom - bounds.top) / 2};
        if (!receiver) {
            const auto role = object.GetNamedString(L"controlType", L"");
            const bool choice = role == L"ListItem" || std::ranges::any_of(selectionTypes,
                [&role](const auto& entry) { return entry.first == role; });
            receiver = choice ? virtualChoiceReceiver(element, bound, point) : bound.window;
        }
    } else {
        const bool hosted = object.GetNamedString(L"kind") == L"hostedPoint";
        json::fields(object, {L"kind", L"x", L"y", L"width", L"height", L"button", L"receiverClass", L"receiverImage"});
        const auto width = json::integer(object, L"width", 1, 16384);
        const auto height = json::integer(object, L"height", 1, 16384);
        RECT client{};
        if (!GetClientRect(bound.window, &client) || client.right != width || client.bottom != height) {
            throw AutomationError("targetWindowResized");
        }
        point = {json::integer(object, L"x", 0, width - 1), json::integer(object, L"y", 0, height - 1)};
        if (!ClientToScreen(bound.window, &point)) throw AutomationError("pointerTargetUnavailable");
        receiver = deepChildAt(bound.window, point);
        if (hosted) {
            const auto identity = identifyHostedSurface(receiver, bound.window);
            const auto expectedImage = json::string(object, L"receiverImage", 32767);
            const auto expectedClass = json::string(object, L"receiverClass", 256);
            if (!identity || identity->processId == bound.pid || !sameReceiver(*identity, {identity->processId, expectedImage, expectedClass, {}})) {
                throw AutomationError("hostedPointerTargetChanged");
            }
            pointer.hosted = identity;
        } else if (object.HasKey(L"receiverImage") || object.HasKey(L"receiverClass")) {
            throw json::Invalid("invalidLocator");
        }
        const auto button = object.GetNamedString(L"button", L"left");
        if (button == L"right") {
            pointer.down = WM_RBUTTONDOWN; pointer.up = WM_RBUTTONUP; pointer.buttons = MK_RBUTTON;
        } else if (button == L"middle") {
            pointer.down = WM_MBUTTONDOWN; pointer.up = WM_MBUTTONUP; pointer.buttons = MK_MBUTTON;
        } else if (button != L"left") throw json::Invalid("invalidPointerButton");
    }
    if (!pointerInScope(bound, pointer) || !IsWindowEnabled(receiver)) throw AutomationError("pointerTargetUnavailable");
    RECT client{};
    auto local = point;
    if (!ScreenToClient(receiver, &local) || !GetClientRect(receiver, &client) || !PtInRect(&client, local)) {
        throw AutomationError("pointerOutsideTarget");
    }
    return pointer;
}

bool pointerIdle() {
    for (const auto key : {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_SHIFT, VK_CONTROL, VK_MENU, VK_LWIN, VK_RWIN}) {
        if ((GetAsyncKeyState(key) & 0x8000) != 0) return false;
    }
    return true;
}

class CursorPosition {
public:
    bool aim(POINT point, bool requireIdle) {
        if (requireIdle && !pointerIdle()) return false;
        aimed_ = point;
        std::promise<DWORD> started;
        auto identity = started.get_future();
        listener_ = std::thread(&CursorPosition::listen, this, std::move(started));
        threadId_ = identity.get();
        if (!threadId_ || !GetCursorPos(&original_)) return false;
        if (changed_.load()) return !requireIdle;
        if (aimed_.x == original_.x && aimed_.y == original_.y) return true;
        awaitingOwnMove_.store(true);
        if (!SetCursorPos(aimed_.x, aimed_.y)) return false;
        moved_ = true;
        const auto deadline = std::chrono::steady_clock::now() + 80ms;
        do {
            POINT actual{};
            if (changed_.load()) return !requireIdle;
            if (GetCursorPos(&actual) && actual.x == aimed_.x && actual.y == aimed_.y) return true;
            std::this_thread::sleep_for(2ms);
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    }

    ~CursorPosition() {
        POINT position{};
        if (moved_ && !changed_.load() && GetCursorPos(&position) && position.x == aimed_.x && position.y == aimed_.y &&
            !changed_.load()) SetCursorPos(original_.x, original_.y);
        if (listener_.joinable()) {
            if (threadId_) PostThreadMessageW(threadId_, WM_QUIT, 0, 0);
            listener_.join();
        }
    }

private:
    static LRESULT CALLBACK monitor(int code, WPARAM message, LPARAM details) {
        if (code == HC_ACTION && message == WM_MOUSEMOVE && active_ && details) {
            const auto& move = *reinterpret_cast<const MSLLHOOKSTRUCT*>(details);
            // SetCursorPos can deliver its move asynchronously. Accept its one expected event.
            if (move.pt.x != active_->aimed_.x || move.pt.y != active_->aimed_.y || !active_->awaitingOwnMove_.exchange(false)) {
                active_->changed_.store(true);
            }
        }
        return CallNextHookEx(nullptr, code, message, details);
    }

    void listen(std::promise<DWORD> started) {
        MSG message{};
        PeekMessageW(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
        active_ = this;
        const auto hook = SetWindowsHookExW(WH_MOUSE_LL, monitor, GetModuleHandleW(nullptr), 0);
        started.set_value(hook ? GetCurrentThreadId() : 0);
        if (hook) {
            while (GetMessageW(&message, nullptr, 0, 0) > 0) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            UnhookWindowsHookEx(hook);
        }
        active_ = nullptr;
    }

    inline static thread_local CursorPosition* active_{};
    std::atomic_bool changed_{};
    std::atomic_bool awaitingOwnMove_{};
    POINT original_{};
    POINT aimed_{};
    std::thread listener_;
    DWORD threadId_{};
    bool moved_{};
};

Result postPointer(const FoundWindow& bound, Pointer pointer, bool click, bool foreground) {
    const DeviceCoordinates physical;
    if (!physical.previous) return {L"blocked", {}, L"coordinateModeUnavailable"};
    CursorPosition cursor;
    const auto aimedAtTarget = [&] {
        const auto hit = WindowFromPhysicalPoint(pointer.screen);
        GUITHREADINFO gui{sizeof(gui)};
        const auto recipientPid = pointer.hosted ? pointer.hosted->processId : bound.pid;
        return inWindow(hit, bound.window, recipientPid) && (hit == pointer.window || IsChild(pointer.window, hit)) &&
            GetGUIThreadInfo(0, &gui) && (!gui.hwndCapture || gui.hwndCapture == pointer.window);
    };
    if ((foreground && !aimedAtTarget()) || !cursor.aim(pointer.screen, foreground)) {
        return {L"blocked", {}, L"pointerTargetObscured"};
    }
    ready(bound, foreground);
    POINT current{};
    if (foreground && (!GetCursorPos(&current) || current.x != pointer.screen.x || current.y != pointer.screen.y ||
        !pointerIdle() || !aimedAtTarget())) return {L"blocked", {}, L"pointerPositionChanged"};
    POINT local = pointer.screen;
    if (!pointerInScope(bound, pointer) || !ScreenToClient(pointer.window, &local)) {
        return {L"blocked", {}, L"pointerTargetUnavailable"};
    }
    const auto position = MAKELPARAM(local.x, local.y);
    if (!PostMessageW(pointer.window, WM_MOUSEMOVE, 0, position)) return {L"blocked", {}, L"pointerMoveRejected"};
    if (!click) {
        std::this_thread::sleep_for(80ms);
        return send(pointer.window, WM_NULL) ? Result{L"ok", {}, {}} : Result{L"unknown", {}, L"hoverDeliveryUnverified"};
    }
    if (pointer.hosted && !pointerInScope(bound, pointer)) return {L"blocked", {}, L"hostedPointerTargetChanged"};
    if (!PostMessageW(pointer.window, pointer.down, pointer.buttons, position)) return {L"blocked", {}, L"pointerPressRejected"};
    if (pointer.hosted && !pointerInScope(bound, pointer)) return {L"unknown", {}, L"hostedPointerTargetChanged"};
    if (!PostMessageW(pointer.window, pointer.up, 0, position)) return {L"unknown", {}, L"pointerReleaseRejected"};
    std::this_thread::sleep_for(60ms);
    return send(pointer.window, WM_NULL) ? Result{L"ok", {}, {}} : Result{L"unknown", {}, L"clickDeliveryUnverified"};
}

struct KeyChord {
    WORD key{};
    bool control{};
    bool shift{};
    bool alternate{};
};

KeyChord keyChord(std::wstring value) {
    static constexpr std::array named{
        std::pair{L"Enter", VK_RETURN}, std::pair{L"Tab", VK_TAB}, std::pair{L"Escape", VK_ESCAPE},
        std::pair{L"Space", VK_SPACE}, std::pair{L"Backspace", VK_BACK}, std::pair{L"Delete", VK_DELETE},
        std::pair{L"Left", VK_LEFT}, std::pair{L"Right", VK_RIGHT}, std::pair{L"Up", VK_UP},
        std::pair{L"Down", VK_DOWN}, std::pair{L"Home", VK_HOME}, std::pair{L"End", VK_END},
        std::pair{L"PageUp", VK_PRIOR}, std::pair{L"PageDown", VK_NEXT},
    };
    KeyChord result;
    for (const auto& [prefix, active] : {std::pair{L"Ctrl+", &result.control},
            std::pair{L"Shift+", &result.shift}, std::pair{L"Alt+", &result.alternate}}) {
        if (value.starts_with(prefix)) {
            *active = true;
            value.erase(0, std::wstring_view(prefix).size());
        }
    }
    for (const auto& [name, key] : named) {
        if (name == value) result.key = static_cast<WORD>(key);
    }
    if ((result.control || result.alternate) && value.size() == 1 && value.front() >= L'A' && value.front() <= L'Z') {
        result.key = static_cast<WORD>(value.front());
    }
    if ((result.alternate && (result.control || result.key == VK_TAB || result.key == VK_ESCAPE || result.key == VK_SPACE)) ||
        (result.control && result.key == VK_ESCAPE)) throw json::Invalid("systemKeyShortcut");
    if (!result.key) throw json::Invalid("unsupportedKey");
    return result;
}

Result runKeys(const FoundWindow& bound, HWND native, const json::IJsonValue& value, bool foreground, bool approved,
               Control control, bool& dispatched) {
    std::vector<KeyChord> keys;
    if (!value) throw json::Invalid("keysRequired");
    if (value.ValueType() == json::JsonValueType::String) {
        keys.push_back(keyChord(std::wstring(value.GetString())));
    } else if (value.ValueType() == json::JsonValueType::Array) {
        const auto array = value.GetArray();
        if (!array.Size() || array.Size() > 12) throw json::Invalid("invalidKeys");
        for (const auto& item : array) keys.push_back(keyChord(std::wstring(item.GetString())));
    } else {
        throw json::Invalid("invalidKeys");
    }
    if (!approved && std::ranges::any_of(keys, [control](const KeyChord& chord) {
            return chord.key == VK_RETURN || chord.alternate ||
                (chord.key == VK_SPACE && (control == Control::button || control == Control::checkbox)) ||
                ((chord.key == VK_DELETE || chord.key == VK_BACK) && control != Control::edit) ||
                (chord.control && (chord.key == L'S' || chord.key == L'P' || chord.key == L'X'));
        })) return {L"blocked", {}, L"submitApprovalRequired"};
    if (!foreground && std::ranges::any_of(keys, [](const KeyChord& chord) { return chord.control || chord.shift || chord.alternate; })) {
        return {L"blocked", {}, L"shortcutRequiresForeground"};
    }
    if (!native) return {L"blocked", {}, L"nativeKeyTargetUnavailable"};
    for (const auto& chord : keys) {
        ready(bound, foreground);
        if (!inWindow(native, bound.window, bound.pid)) throw AutomationError("controlChanged");
        if (!foreground) {
            const auto scan = static_cast<LPARAM>(MapVirtualKeyW(chord.key, MAPVK_VK_TO_VSC) << 16);
            dispatched = true;
            const auto down = send(native, WM_KEYDOWN, chord.key, 1 | scan);
            const auto up = send(native, WM_KEYUP, chord.key, 1 | scan | 0xC0000000);
            if (!down || !up) return {L"unknown", {}, L"keyDispatchUnverified"};
            continue;
        }
        GUITHREADINFO gui{sizeof(gui)};
        if (!GetGUIThreadInfo(0, &gui) || gui.hwndFocus != native || !pointerIdle()) {
            throw AutomationError("keyTargetNotFocused");
        }
        std::array<INPUT, 8> events{};
        size_t count{};
        const auto add = [&](WORD vk, DWORD flags) {
            auto& event = events[count++];
            event.type = INPUT_KEYBOARD;
            event.ki.wVk = vk;
            event.ki.dwFlags = flags;
        };
        if (chord.control) add(VK_CONTROL, 0);
        if (chord.shift) add(VK_SHIFT, 0);
        if (chord.alternate) add(VK_MENU, 0);
        add(chord.key, 0);
        add(chord.key, KEYEVENTF_KEYUP);
        if (chord.alternate) add(VK_MENU, KEYEVENTF_KEYUP);
        if (chord.shift) add(VK_SHIFT, KEYEVENTF_KEYUP);
        if (chord.control) add(VK_CONTROL, KEYEVENTF_KEYUP);
        ready(bound, true);
        if (!GetGUIThreadInfo(0, &gui) || gui.hwndFocus != native) throw AutomationError("keyTargetNotFocused");
        const auto inserted = SendInput(static_cast<UINT>(count), events.data(), sizeof(INPUT));
        if (inserted != count) return {inserted || dispatched ? L"unknown" : L"blocked", {}, L"keyDispatchRejected"};
        dispatched = true;
    }
    return {L"ok", {}, {}};
}

std::wstring capturePrint(HWND window, DWORD pid, const Target& target) {
    const DeviceCoordinates physical;
    const auto identity = verifyTarget(window, target);
    RECT client{};
    if (!physical.previous || !identity || identity->processId != pid || !GetClientRect(window, &client) ||
        client.right < 1 || client.bottom < 1 || static_cast<int64_t>(client.right) * client.bottom > 16'000'000) return {};
    const auto dc = CreateCompatibleDC(nullptr);
    if (!dc) return {};
    struct DeleteDc { HDC value; ~DeleteDc() { DeleteDC(value); } } deleteDc{dc};
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = client.right;
    info.bmiHeader.biHeight = -client.bottom;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* pixels{};
    const auto bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    if (!bitmap) return {};
    struct DeleteBitmap { HBITMAP value; ~DeleteBitmap() { DeleteObject(value); } } deleteBitmap{bitmap};
    const auto previous = SelectObject(dc, bitmap);
    if (!previous || previous == HGDI_ERROR) return {};
    struct RestoreBitmap { HDC dc; HGDIOBJ previous; ~RestoreBitmap() { SelectObject(dc, previous); } } restore{dc, previous};
    const auto area = static_cast<size_t>(client.right) * client.bottom;
    std::memset(pixels, 0, area * sizeof(uint32_t));
    if (!PrintWindow(window, dc, PW_CLIENTONLY | 2)) return {};
    GdiFlush();
    const auto* values = static_cast<const uint32_t*>(pixels);
    uint64_t digest = 14695981039346656037ULL;
    bool varied = false;
    for (size_t index = 0; index < area; index += 31) {
        const auto pixel = values[index] & 0xFFFFFF;
        varied |= pixel != (values[0] & 0xFFFFFF);
        digest = (digest ^ pixel) * 1099511628211ULL;
    }
    return varied ? std::to_wstring(client.right) + L"x" + std::to_wstring(client.bottom) + L":" + std::to_wstring(digest) : L"";
}

std::wstring snapshot(const FoundWindow& target) {
    static std::atomic_bool active{};
    if (active.exchange(true)) throw AutomationError("captureBusy");
    std::promise<std::wstring> promise;
    auto output = promise.get_future();
    try {
        std::thread([window = target.window, pid = target.pid, identity = target.target, promise = std::move(promise)]() mutable {
            try { promise.set_value(capturePrint(window, pid, identity)); }
            catch (...) { promise.set_exception(std::current_exception()); }
            active.store(false);
        }).detach();
    } catch (...) {
        active.store(false);
        throw;
    }
    if (output.wait_for(1500ms) != std::future_status::ready) throw AutomationError("captureTimedOut");
    auto value = output.get();
    if (value.empty()) throw AutomationError("captureUnavailable");
    return value;
}

} // namespace

Target parseTarget(const json::JsonObject& value, bool recording) {
    json::fields(value, {L"kind", L"image", L"className", L"title", L"hwnd", L"pid", L"ownerClassName"});
    if ((!recording || value.HasKey(L"kind")) && json::string(value, L"kind") != L"desktop") {
        throw json::Invalid("wrongTargetKind");
    }
    Target result{json::string(value, L"image", 32767), json::string(value, L"className", 256),
        value.HasKey(L"title") ? std::wstring(value.GetNamedString(L"title")) : std::wstring{}};
    const std::filesystem::path image(result.image);
    if (!image.is_absolute() || result.title.size() > 383 ||
        result.title.find(L'\0') != std::wstring::npos) throw json::Invalid("invalidTarget");
    result.image = image.lexically_normal().make_preferred().wstring();
    if (recording || value.HasKey(L"hwnd")) {
        const auto text = json::string(value, L"hwnd", 20);
        if (text.find_first_not_of(L"0123456789") != std::wstring::npos) throw json::Invalid("invalidWindowHandle");
        try { result.window = reinterpret_cast<HWND>(static_cast<UINT_PTR>(std::stoull(text))); }
        catch (const std::out_of_range&) { throw json::Invalid("invalidWindowHandle"); }
        if (!result.window) throw json::Invalid("invalidWindowHandle");
    }
    if (value.HasKey(L"pid")) {
        if (!recording) throw json::Invalid("invalidTarget");
        result.processId = static_cast<DWORD>(json::integer(value, L"pid", 1, std::numeric_limits<int>::max()));
    }
    if (value.HasKey(L"ownerClassName")) {
        if (recording) throw json::Invalid("invalidTarget");
        result.ownerClassName = json::string(value, L"ownerClassName", 256);
    }
    return result;
}

std::optional<WindowIdentity> verifyTarget(HWND window, const Target& target) {
    auto identity = identifyWindow(window, !target.ownerClassName.empty());
    if (!identity || identity->processId == GetCurrentProcessId() || identity->className != target.className ||
        (target.processId && identity->processId != target.processId) ||
        (!target.title.empty() && target.title != identity->title) ||
        CompareStringOrdinal(identity->image.c_str(), -1, target.image.c_str(), -1, TRUE) != CSTR_EQUAL) return std::nullopt;
    if (!target.ownerClassName.empty()) {
        const auto owner = GetAncestor(window, GA_ROOTOWNER);
        const auto anchor = identifyWindow(owner);
        if (!anchor || anchor->className != target.ownerClassName || !isOwnedBy(window, owner, identity->processId)) return std::nullopt;
    }
    return identity;
}

json::JsonObject describeTarget(const WindowIdentity& identity, std::wstring_view ownerClassName) {
    json::JsonObject description;
    json::put(description, L"kind", L"desktop");
    json::put(description, L"image", identity.image);
    json::put(description, L"className", identity.className);
    if (!identity.title.empty()) json::put(description, L"title", identity.title);
    if (!ownerClassName.empty()) json::put(description, L"ownerClassName", std::wstring(ownerClassName));
    return description;
}

bool possibleSubmitLabel(std::wstring_view original) {
    std::wstring label(original);
    std::transform(label.begin(), label.end(), label.begin(), [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
    if (label.empty() || label == L"ok" || label == L"yes" || label == L"done") return true;
    for (const std::wstring_view term : {L"submit", L"save", L"send", L"approve", L"confirm", L"publish", L"post", L"apply",
            L"delete", L"purchase", L"transfer", L"export", L"提交", L"保存", L"发送", L"审批", L"确认", L"入账", L"过账",
            L"发布", L"删除", L"支付", L"转账", L"导出", L"确定"}) {
        if (label.find(term) != std::wstring::npos) return true;
    }
    return false;
}

Result execute(const Target& target, std::wstring_view action, const json::IJsonValue& rawLocator,
               const json::IJsonValue& value, bool foreground, bool approved) {
    bool dispatched = false;
    try {
        const auto bound = bind(target);
        ready(bound, foreground);
        if (!rawLocator || rawLocator.ValueType() != json::JsonValueType::Object) throw json::Invalid("invalidLocator");
        const auto object = rawLocator.GetObject();
        const auto kind = json::string(object, L"kind");
        if (kind == L"focusedCell" && (action == L"read" || action == L"copy")) {
            json::fields(object, {L"kind"});
            if (!foreground) throw AutomationError("cellRequiresForeground");
            auto cell = focusedCell(bound);
            return {L"ok", readValue(cell, Selector{{{}, Control::text}, UIA_DataItemControlTypeId}), {}};
        }
        if (kind == L"screenshot" && action == L"read") {
            json::fields(object, {L"kind"});
            auto result = snapshot(bound);
            ready(bound, foreground);
            return {L"ok", std::move(result), {}};
        }
        if (kind == L"window" && action == L"wait") {
            json::fields(object, {L"kind"});
            const auto delay = value ? value.GetNumber() : 0;
            if (!(delay >= 0 && delay <= 3000) || delay != static_cast<int>(delay)) throw json::Invalid("invalidWait");
            std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<int>(delay)));
            ready(bound, foreground);
            return {L"ok", {}, {}};
        }
        std::optional<ScopedUia> ui;
        std::optional<Selector> locator;
        Element element;
        if (kind == L"uia" || kind == L"grid") {
            locator = kind == L"uia" ? parseLocator(object) : Selector{{{}, Control::text}, UIA_DataItemControlTypeId};
            if (locator->selectionState && action != L"read" && action != L"copy" && action != L"wait") {
                throw json::Invalid("invalidLocator");
            }
            ui.emplace(bound.pid, bound.window, DesktopApplication{target.image, target.className}, !target.ownerClassName.empty());
            const auto resolve = [&] { return kind == L"uia" ? locate(*ui, *locator, bound.pid) : gridCell(*ui, object, bound.pid); };
            if (action == L"wait") {
                const auto expected = value ? std::wstring(value.GetString()) : std::wstring{};
                if (expected.size() > 8192) throw json::Invalid("invalidWait");
                if (locator->selectionState && expected != L"selected" && expected != L"unselected") {
                    throw json::Invalid("invalidWait");
                }
                const auto deadline = std::chrono::steady_clock::now() + 2s;
                do {
                    ready(bound, foreground);
                    try {
                        const auto text = readValue(resolve(), *locator);
                        if (locator->selectionState ? text == expected : text.find(expected) != std::wstring::npos) {
                            return {L"ok", text, {}};
                        }
                    } catch (const AutomationError& error) {
                        if (!error.retryable) throw;
                    }
                    std::this_thread::sleep_for(35ms);
                } while (std::chrono::steady_clock::now() < deadline);
                return {L"blocked", {}, L"conditionNotObserved"};
            }
            element = resolve();
        } else if ((kind != L"point" && kind != L"hostedPoint") || (action != L"click" && action != L"hover")) {
            throw json::Invalid("invalidLocator");
        }
        if (action == L"read" || action == L"copy") return {L"ok", readValue(element, *locator), {}};
        if (action == L"click" || action == L"hover") {
            if (action == L"click" && !approved && (!element ||
                (locator->locator.control == Control::button && possibleSubmitLabel(ScopedUia::name(element))))) {
                return {L"blocked", {}, L"submitApprovalRequired"};
            }
            return postPointer(bound, pointerAt(bound, object, element), action == L"click", foreground);
        }
        const auto native = nativeWindow(element, bound);
        if (action == L"keys") return runKeys(bound, native, value, foreground, approved, locator->locator.control, dispatched);
        if (!locator || locator->locator.control != Control::edit) throw AutomationError("editControlRequired");
        if (action == L"paste" && !value) {
            if (!nativeEdit(native)) throw AutomationError("nativeClipboardTargetUnavailable");
            ready(bound, foreground);
            if (!inWindow(native, bound.window, bound.pid)) throw AutomationError("controlChanged");
            dispatched = true;
            if (!send(native, WM_PASTE)) return {L"unknown", {}, L"clipboardDispatchUnverified"};
            return {L"ok", readValue(element, *locator), {}};
        }
        if ((action != L"fill" && action != L"paste") || !value) throw json::Invalid("invalidAction");
        const std::wstring text(value.GetString());
        if (text.size() > 8192 || text.find(L'\0') != std::wstring::npos) throw json::Invalid("invalidValue");
        if (readValue(element, *locator) == text) return {L"ok", text, {}};
        ScopedUia::canAct(Action::setValue, element);
        ready(bound, foreground);
        if (!foreground) {
            if (!nativeEdit(native) || !inWindow(native, bound.window, bound.pid)) {
                return {L"blocked", {}, L"backgroundEditUnavailable"};
            }
            dispatched = true;
            const auto written = send(native, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(text.c_str()));
            if (!written || !*written) return {L"unknown", {}, L"backgroundEditUnverified"};
        } else {
            ScopedUia::setValue(element, text, dispatched);
        }
        ready(bound, foreground);
        const auto observed = readValue(locate(*ui, *locator, bound.pid), *locator);
        return observed == text ? Result{L"ok", observed, {}} : Result{L"unknown", {}, L"readbackMismatch"};
    } catch (const json::Invalid&) {
        return {L"blocked", {}, L"invalidActionContract"};
    } catch (const AutomationError& error) {
        const auto reason = winrt::to_hstring(error.what());
        return {dispatched ? L"unknown" : L"blocked", {}, std::wstring(reason)};
    } catch (const winrt::hresult_error&) {
        return {dispatched ? L"unknown" : L"blocked", {}, L"operationUnavailable"};
    }
}

std::wstring readStatusText(const Element& element) {
    return readValue(element, Selector{{{}, Control::text}});
}

std::wstring readEditText(ScopedUia& ui, const Element& owner, const std::wstring& automationId) {
    const Selector selector{{automationId, Control::edit}};
    const auto element = verifyElement(ui.locate(owner, selector.locator), selector);
    ScopedUia::canAct(Action::setValue, element);
    auto text = readValue(element, selector);
    if (text.size() > 256) throw AutomationError("valueTooLarge");
    return text;
}

SelectionStates readSelectionStates(ScopedUia& ui, const Element& owner, DWORD pid) {
    SelectionStates states;
    const auto automation = automationClient();
    VARIANT enabled{};
    enabled.vt = VT_BOOL;
    enabled.boolVal = VARIANT_TRUE;
    ComPtr<IUIAutomationCondition> selectable, toggleable, choice;
    if (FAILED(automation->CreatePropertyCondition(UIA_IsSelectionItemPatternAvailablePropertyId, enabled, &selectable)) ||
        FAILED(automation->CreatePropertyCondition(UIA_IsTogglePatternAvailablePropertyId, enabled, &toggleable)) ||
        FAILED(automation->CreateOrCondition(selectable.Get(), toggleable.Get(), &choice))) return states;
    ComPtr<IUIAutomationElementArray> elements;
    int count{};
    if (FAILED(owner->FindAll(TreeScope_Descendants, choice.Get(), &elements)) || !elements ||
        FAILED(elements->get_Length(&count)) || count > 120) return states;
    for (int index = 0; index < count && states.size() < 24; ++index) {
        try {
            Element element;
            CONTROLTYPEID type{};
            int process{};
            if (FAILED(elements->GetElement(index, &element)) || !element ||
                FAILED(element->get_CurrentControlType(&type)) || FAILED(element->get_CurrentProcessId(&process)) ||
                static_cast<DWORD>(process) != pid || !ScopedUia::visible(element) || ScopedUia::sensitive(element)) continue;
            const auto state = selectionState(element);
            std::wstring label;
            if (state) {
                if (const auto locator = describeControl(*automation.Get(), ui, owner, element, pid, type, label)) {
                    states.emplace(std::wstring(locator->Stringify()), *state);
                }
            }
        } catch (const AutomationError&) {
        }
    }
    return states;
}

std::optional<json::JsonObject> controlAt(HWND root, DWORD pid, const POINT* point, bool requireEdit,
                                         std::wstring& label, HWND native, bool allowOwned) {
    const auto identity = identifyWindow(root, allowOwned);
    if (!identity || identity->processId != pid) return std::nullopt;
    const DeviceCoordinates physical;
    if (!physical.previous) return std::nullopt;
    try {
        const auto automation = automationClient();
        Element element;
        if (point && native && native != root && inWindow(native, root, pid)) {
            if (GetForegroundWindow() == root && WindowFromPhysicalPoint(*point) == native) {
                Element hit;
                if (SUCCEEDED(automation->ElementFromPoint(*point, &hit)) && hit) {
                    int hitPid{};
                    CONTROLTYPEID hitType{};
                    if (SUCCEEDED(hit->get_CurrentProcessId(&hitPid)) && static_cast<DWORD>(hitPid) == pid &&
                        SUCCEEDED(hit->get_CurrentControlType(&hitType)) &&
                        (hitType == UIA_ListItemControlTypeId || hitType == UIA_TreeItemControlTypeId ||
                         hitType == UIA_TabItemControlTypeId)) element = std::move(hit);
                }
            }
            if (!element && FAILED(automation->ElementFromHandle(native, element.GetAddressOf()))) return std::nullopt;
        } else if (point) {
            if (GetForegroundWindow() != root || GetAncestor(WindowFromPhysicalPoint(*point), GA_ROOT) != root ||
                FAILED(automation->ElementFromPoint(*point, element.GetAddressOf()))) return std::nullopt;
        } else if (GetForegroundWindow() == root) {
            GUITHREADINFO gui{sizeof(gui)};
            if (!GetGUIThreadInfo(0, &gui) || (native && native != gui.hwndFocus)) return std::nullopt;
            if (FAILED(automation->GetFocusedElement(element.GetAddressOf())) || !element) {
                if (!native || FAILED(automation->ElementFromHandle(native, element.ReleaseAndGetAddressOf()))) return std::nullopt;
            }
        } else if (!native || !inWindow(native, root, pid) || FAILED(automation->ElementFromHandle(native, element.GetAddressOf()))) {
            return std::nullopt;
        }
        if (!element) return std::nullopt;
        int actualPid{};
        CONTROLTYPEID actualType{};
        if (FAILED(element->get_CurrentProcessId(&actualPid)) || static_cast<DWORD>(actualPid) != pid ||
            FAILED(element->get_CurrentControlType(&actualType)) || !ScopedUia::visible(element) || ScopedUia::sensitive(element)) {
            return std::nullopt;
        }
        ScopedUia ui(pid, root, {identity->image, identity->className}, allowOwned);
        const auto owner = ui.window();
        if (!requireEdit && actualType == UIA_DataItemControlTypeId) return describeCell(element, owner, pid, label);
        if (requireEdit && actualType != UIA_EditControlTypeId) return std::nullopt;
        return describeControl(*automation.Get(), ui, owner, element, pid, actualType, label);
    } catch (const AutomationError&) {
        return std::nullopt;
    }
}

} // namespace lingxi::desktop_skill
