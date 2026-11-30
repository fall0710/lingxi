#include "automation/windows/uia.hpp"
#include "automation/windows/window_identity.hpp"

#include <OleAuto.h>
#include <filesystem>
#include <cwctype>

namespace lingxi {
namespace {

using Microsoft::WRL::ComPtr;

struct FixtureIdentity {
    const wchar_t* executable;
    std::wstring_view windowClass;
    std::wstring_view title;
};

FixtureIdentity identity(Profile profile) {
    if (profile == Profile::resume) {
        return {L"lingxi-resume-fixture.exe", L"Lingxi.ResumeFixture.v1", L"Lingxi Resume Fixture"};
    }
    return {L"lingxi-report-fixture.exe", L"Lingxi.ReportFixture.v1", L"Lingxi Report Fixture"};
}

void check(HRESULT result, const char* code, bool retryable = false) {
    if (FAILED(result)) {
        throw AutomationError(code, retryable);
    }
}

struct Bstr {
    BSTR value{};
    ~Bstr() { SysFreeString(value); }
    std::wstring text() const { return value ? std::wstring(value, SysStringLen(value)) : std::wstring{}; }
};

struct Variant {
    VARIANT value{};
    ~Variant() { VariantClear(&value); }
};

CONTROLTYPEID typeId(Control control) {
    switch (control) {
    case Control::edit: return UIA_EditControlTypeId;
    case Control::list: return UIA_ListControlTypeId;
    case Control::button: return UIA_ButtonControlTypeId;
    case Control::text: return UIA_TextControlTypeId;
    case Control::checkbox: return UIA_CheckBoxControlTypeId;
    case Control::listItem: return UIA_ListItemControlTypeId;
    }
    throw AutomationError("unsupportedControlType");
}

std::wstring automationId(const Element& control) {
    Bstr id;
    check(control->get_CurrentAutomationId(&id.value), "automationIdUnavailable", true);
    return id.text();
}

template <typename T>
ComPtr<T> pattern(const Element& element, PATTERNID id) {
    ComPtr<T> result;
    check(element->GetCurrentPatternAs(id, IID_PPV_ARGS(result.GetAddressOf())), "patternUnavailable");
    if (!result) {
        throw AutomationError("patternUnavailable");
    }
    return result;
}

bool checkedState(const ComPtr<IUIAutomationTogglePattern>& toggle) {
    ToggleState state{};
    check(toggle->get_CurrentToggleState(&state), "toggleStateUnavailable", true);
    if (state != ToggleState_On && state != ToggleState_Off) {
        throw AutomationError("indeterminateToggle");
    }
    return state == ToggleState_On;
}

ComPtr<IUIAutomationValuePattern> writableValue(const Element& element) {
    BOOL password = TRUE;
    check(element->get_CurrentIsPassword(&password), "passwordPropertyUnavailable");
    if (password) {
        throw AutomationError("sensitiveField");
    }
    auto result = pattern<IUIAutomationValuePattern>(element, UIA_ValuePatternId);
    BOOL readOnly = TRUE;
    check(result->get_CurrentIsReadOnly(&readOnly), "readOnlyPropertyUnavailable");
    if (readOnly) {
        throw AutomationError("readOnlyField");
    }
    return result;
}

struct WindowSearch {
    DWORD processId;
    FixtureIdentity identity;
    HWND match{};
    int matches{};
    bool unexpected{};
};

BOOL CALLBACK findWindows(HWND window, LPARAM parameter) {
    auto& result = *reinterpret_cast<WindowSearch*>(parameter);
    DWORD processId = 0;
    GetWindowThreadProcessId(window, &processId);
    if (processId != result.processId || !IsWindowVisible(window)) {
        return TRUE;
    }
    wchar_t className[128]{};
    wchar_t title[128]{};
    GetClassNameW(window, className, static_cast<int>(std::size(className)));
    GetWindowTextW(window, title, static_cast<int>(std::size(title)));
    if (std::wstring_view(className) == result.identity.windowClass && std::wstring_view(title) == result.identity.title &&
        !GetWindow(window, GW_OWNER)) {
        result.match = window;
        ++result.matches;
    } else {
        result.unexpected = true;
    }
    return TRUE;
}

bool isFixtureImage(HANDLE process, const wchar_t* executable) {
    std::wstring image(32768, L'\0');
    DWORD length = static_cast<DWORD>(image.size());
    if (!QueryFullProcessImageNameW(process, 0, image.data(), &length)) {
        return false;
    }
    image.resize(length);
    std::wstring worker(32768, L'\0');
    const DWORD workerLength = GetModuleFileNameW(nullptr, worker.data(), static_cast<DWORD>(worker.size()));
    if (workerLength == 0 || workerLength == worker.size()) {
        return false;
    }
    worker.resize(workerLength);
    const auto fixture = std::filesystem::path(worker).parent_path() / executable;
    return CompareStringOrdinal(image.c_str(), -1, fixture.c_str(), -1, TRUE) == CSTR_EQUAL;
}

void checkProcess(const Element& element, DWORD expected, const char* code) {
    int actual = 0;
    check(element->get_CurrentProcessId(&actual), code);
    if (static_cast<DWORD>(actual) != expected) {
        throw AutomationError(code);
    }
}

} // namespace

ScopedUia::ScopedUia(DWORD processId, Profile profile)
    : processId_(processId), profile_(profile),
      process_(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, processId)) {
    if (!process_ || !isFixtureImage(process_.get(), identity(profile_).executable)) {
        throw AutomationError("wrongWindow");
    }
    check(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                           IID_PPV_ARGS(automation_.GetAddressOf())), "uiaInitializationFailed");
}

ScopedUia::ScopedUia(DWORD processId, HWND window, DesktopApplication application, bool allowOwned)
    : processId_(processId), profile_(Profile::desktop),
      process_(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, processId)),
      boundWindow_(window), application_(std::move(application)), allowOwned_(allowOwned) {
    if (!process_ || processId_ == GetCurrentProcessId()) {
        throw AutomationError("wrongWindow");
    }
    check(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                           IID_PPV_ARGS(automation_.GetAddressOf())), "uiaInitializationFailed");
}

HWND parseWindowHandle(const json::JsonObject& body) {
    const auto value = json::string(body, L"windowHandle", 20);
    if (value.find_first_not_of(L"0123456789") != std::wstring::npos) {
        throw json::Invalid("invalidWindowHandle");
    }
    try {
        const auto handle = std::stoull(value);
        if (handle != 0) return reinterpret_cast<HWND>(static_cast<UINT_PTR>(handle));
    } catch (const std::out_of_range&) {
    }
    throw json::Invalid("invalidWindowHandle");
}

Element ScopedUia::window() {
    if (WaitForSingleObject(process_.get(), 0) != WAIT_TIMEOUT) {
        throw AutomationError("targetExited");
    }
    if (application_) {
        const auto actual = identifyWindow(boundWindow_, allowOwned_);
        if (!actual || actual->processId != processId_ || actual->className != application_->className ||
            CompareStringOrdinal(actual->image.c_str(), -1, application_->image.c_str(), -1, TRUE) != CSTR_EQUAL) {
            throw AutomationError("targetWindowChanged");
        }
        const auto popup = GetLastActivePopup(boundWindow_);
        if (!IsWindowEnabled(boundWindow_) || IsIconic(boundWindow_) ||
            (popup && popup != boundWindow_ && IsWindowVisible(popup))) {
            throw AutomationError("windowNotReady");
        }
        Element result;
        check(automation_->ElementFromHandle(boundWindow_, result.GetAddressOf()), "uiaWindowUnavailable", true);
        if (!result) throw AutomationError("uiaWindowUnavailable", true);
        checkProcess(result, processId_, "wrongWindow");
        return result;
    }
    WindowSearch search{processId_, identity(profile_)};
    if (!EnumWindows(findWindows, reinterpret_cast<LPARAM>(&search))) {
        throw AutomationError("windowEnumerationFailed");
    }
    if (search.unexpected) {
        throw AutomationError("unexpectedWindow");
    }
    if (search.matches != 1) {
        throw AutomationError(search.matches ? "ambiguousWindow" : "windowNotFound",
                              !boundWindow_ && !search.matches, search.matches);
    }
    if (boundWindow_ && boundWindow_ != search.match) {
        throw AutomationError("boundWindowChanged");
    }
    if (!IsWindowEnabled(search.match) || IsIconic(search.match)) {
        throw AutomationError("windowNotReady");
    }
    Element result;
    check(automation_->ElementFromHandle(search.match, result.GetAddressOf()), "uiaWindowUnavailable", true);
    if (!result) {
        throw AutomationError("uiaWindowUnavailable", true);
    }
    checkProcess(result, processId_, "wrongWindow");
    boundWindow_ = search.match;
    return result;
}

Element ScopedUia::unique(const Element& parent, PROPERTYID property, const std::wstring& value,
                          CONTROLTYPEID controlType) const {
    Variant propertyValue;
    propertyValue.value.vt = VT_BSTR;
    propertyValue.value.bstrVal = SysAllocString(value.c_str());
    if (!propertyValue.value.bstrVal) {
        throw AutomationError("selectorAllocationFailed");
    }
    VARIANT typeValue{};
    typeValue.vt = VT_I4;
    typeValue.lVal = controlType;
    ComPtr<IUIAutomationCondition> byProperty, byType, combined;
    check(automation_->CreatePropertyCondition(property, propertyValue.value, byProperty.GetAddressOf()), "selectorFailed");
    check(automation_->CreatePropertyCondition(UIA_ControlTypePropertyId, typeValue, byType.GetAddressOf()), "selectorFailed");
    check(automation_->CreateAndCondition(byProperty.Get(), byType.Get(), combined.GetAddressOf()), "selectorFailed");
    ComPtr<IUIAutomationElementArray> matches;
    check(parent->FindAll(TreeScope_Descendants, combined.Get(), matches.GetAddressOf()), "locationFailed", true);
    int count = 0;
    check(matches->get_Length(&count), "locationFailed", true);
    if (count != 1) {
        throw AutomationError(count ? "ambiguousControl" : "controlNotFound", count == 0, count);
    }
    Element result;
    check(matches->GetElement(0, result.GetAddressOf()), "locationFailed", true);
    checkProcess(result, processId_, "controlOutsideTarget");
    return result;
}

Element ScopedUia::locate(const Element& scope, const Locator& locator) const {
    if (locator.automationId.empty()) {
        return unique(scope, UIA_NamePropertyId, locator.name, typeId(locator.control));
    }
    const auto result = unique(scope, UIA_AutomationIdPropertyId, locator.automationId, typeId(locator.control));
    if (!locator.expectedName.empty() && name(result) != locator.expectedName) {
        throw AutomationError("targetLabelChanged");
    }
    return result;
}

std::vector<Element> ScopedUia::enumerate(const Element& scope, Control control) const {
    VARIANT value{};
    value.vt = VT_I4;
    value.lVal = typeId(control);
    ComPtr<IUIAutomationCondition> condition;
    check(automation_->CreatePropertyCondition(UIA_ControlTypePropertyId, value, condition.GetAddressOf()), "selectorFailed");
    ComPtr<IUIAutomationElementArray> elements;
    check(scope->FindAll(TreeScope_Descendants, condition.Get(), &elements), "locationFailed", true);
    int count{};
    check(elements->get_Length(&count), "locationFailed", true);
    if (count > 180) throw AutomationError("controlTreeTooLarge");
    std::vector<Element> results;
    for (int index = 0; index < count; ++index) {
        Element element;
        if (SUCCEEDED(elements->GetElement(index, &element)) && element) {
            int pid{};
            if (SUCCEEDED(element->get_CurrentProcessId(&pid)) && static_cast<DWORD>(pid) == processId_) {
                results.push_back(std::move(element));
            }
        }
    }
    return results;
}

std::optional<Locator> ScopedUia::describe(const Element& scope, const Element& element, Control control) const {
    const auto id = automationId(element);
    const auto label = name(element);
    for (const auto& candidate : {Locator{id, control}, Locator{{}, control, label}}) {
        const auto& identifier = candidate.automationId.empty() ? candidate.name : candidate.automationId;
        if (identifier.empty() || identifier.size() > 256) continue;
        try {
            const auto verified = locate(scope, candidate);
            BOOL same{};
            if (SUCCEEDED(automation_->CompareElements(element.Get(), verified.Get(), &same)) && same) {
                return candidate;
            }
        } catch (const AutomationError&) {
        }
    }
    return std::nullopt;
}

Element ScopedUia::buttonAt(POINT point) const {
    const auto native = WindowFromPoint(point);
    if (!native || GetAncestor(native, GA_ROOT) != boundWindow_ || GetForegroundWindow() != boundWindow_) {
        return {};
    }
    Element element;
    if (FAILED(automation_->ElementFromPoint(point, &element)) || !element) return {};
    int processId{};
    CONTROLTYPEID type{};
    if (FAILED(element->get_CurrentProcessId(&processId)) || static_cast<DWORD>(processId) != processId_ ||
        FAILED(element->get_CurrentControlType(&type)) || type != UIA_ButtonControlTypeId) return {};
    return element;
}

std::wstring ScopedUia::selectedName(const Element& element) {
    const auto selector = pattern<IUIAutomationSelectionPattern>(element, UIA_SelectionPatternId);
    ComPtr<IUIAutomationElementArray> selected;
    check(selector->GetCurrentSelection(&selected), "selectionUnavailable", true);
    int count{};
    check(selected->get_Length(&count), "selectionUnavailable", true);
    if (count != 1) return {};
    Element item;
    check(selected->GetElement(0, &item), "selectionUnavailable", true);
    return name(item);
}

bool ScopedUia::sensitive(const Element& element) {
    BOOL password = TRUE;
    if (FAILED(element->get_CurrentIsPassword(&password)) || password) return true;
    auto descriptor = name(element) + L" " + automationId(element);
    std::transform(descriptor.begin(), descriptor.end(), descriptor.begin(),
        [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
    for (const std::wstring_view term : {L"password", L"passcode", L"otp", L"token", L"密码", L"验证码", L"密钥"}) {
        if (descriptor.find(term) != std::wstring::npos) return true;
    }
    return false;
}

bool ScopedUia::visible(const Element& element) {
    BOOL offscreen = TRUE;
    return SUCCEEDED(element->get_CurrentIsOffscreen(&offscreen)) && !offscreen;
}

bool ScopedUia::checked(const Element& element) {
    return checkedState(pattern<IUIAutomationTogglePattern>(element, UIA_TogglePatternId));
}

Element ScopedUia::listItem(const Element& scope, const std::wstring& itemName) const {
    return unique(scope, UIA_NamePropertyId, itemName, UIA_ListItemControlTypeId);
}

bool ScopedUia::focused() const {
    GUITHREADINFO info{};
    info.cbSize = sizeof(info);
    return GetForegroundWindow() == boundWindow_ &&
           GetGUIThreadInfo(GetWindowThreadProcessId(boundWindow_, nullptr), &info) &&
           info.hwndActive == boundWindow_ && info.hwndFocus &&
           (info.hwndFocus == boundWindow_ || IsChild(boundWindow_, info.hwndFocus));
}

std::wstring ScopedUia::name(const Element& element) {
    Bstr value;
    check(element->get_CurrentName(&value.value), "nameUnavailable", true);
    return value.text();
}

std::wstring ScopedUia::value(const Element& element) {
    Bstr value;
    check(writableValue(element)->get_CurrentValue(&value.value), "valueUnavailable", true);
    return value.text();
}

bool ScopedUia::selected(const Element& element) {
    BOOL selected = FALSE;
    check(pattern<IUIAutomationSelectionItemPattern>(element, UIA_SelectionItemPatternId)
              ->get_CurrentIsSelected(&selected), "selectionUnavailable", true);
    return selected != FALSE;
}

void ScopedUia::canAct(Action action, const Element& element) {
    if (action == Action::readText) return;
    BOOL enabled = FALSE;
    check(element->get_CurrentIsEnabled(&enabled), "enabledStateUnavailable", true);
    if (!enabled) {
        throw AutomationError("controlDisabled");
    }
    switch (action) {
    case Action::setValue:
        writableValue(element);
        break;
    case Action::selectItem:
        pattern<IUIAutomationSelectionItemPattern>(element, UIA_SelectionItemPatternId);
        break;
    case Action::invoke:
        pattern<IUIAutomationInvokePattern>(element, UIA_InvokePatternId);
        break;
    case Action::toggle:
        checked(element);
        break;
    default:
        break;
    }
}

void ScopedUia::focus(const Element& element, bool& dispatched) {
    dispatched = true;
    check(element->SetFocus(), "focusFailed");
}

void ScopedUia::setValue(const Element& element, const std::wstring& value, bool& dispatched) {
    const auto writer = writableValue(element);
    const Bstr text{SysAllocString(value.c_str())};
    if (!text.value) {
        throw AutomationError("valueAllocationFailed");
    }
    dispatched = true;
    check(writer->SetValue(text.value), "setValueFailed");
}

void ScopedUia::select(const Element& element, bool& dispatched) {
    const auto selector = pattern<IUIAutomationSelectionItemPattern>(element, UIA_SelectionItemPatternId);
    dispatched = true;
    check(selector->Select(), "selectItemFailed");
}

void ScopedUia::invoke(const Element& element, bool& dispatched) {
    const auto invoker = pattern<IUIAutomationInvokePattern>(element, UIA_InvokePatternId);
    dispatched = true;
    check(invoker->Invoke(), "invokeFailed");
}

void ScopedUia::setChecked(const Element& element, bool checked, bool& dispatched) {
    const auto toggle = pattern<IUIAutomationTogglePattern>(element, UIA_TogglePatternId);
    if (checkedState(toggle) == checked) return;
    dispatched = true;
    check(toggle->Toggle(), "toggleFailed");
}

} // namespace lingxi
