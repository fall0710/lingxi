#pragma once

#include "automation/windows/handle.hpp"

#include <objbase.h>
#include <UIAutomation.h>
#include <wrl/client.h>

#include "workflow/workflow.hpp"

namespace lingxi {

struct AutomationError : std::runtime_error {
    AutomationError(const char* code, bool mayRetry = false, int matches = -1)
        : std::runtime_error(code), retryable(mayRetry), matchCount(matches) {}
    bool retryable;
    int matchCount;
};

using Element = Microsoft::WRL::ComPtr<IUIAutomationElement>;

class ScopedUia {
public:
    explicit ScopedUia(DWORD processId, Profile profile = Profile::report);
    ScopedUia(DWORD processId, HWND window, DesktopApplication application, bool allowOwned = false);
    Element window();
    Element locate(const Element& scope, const Locator& locator) const;
    Element listItem(const Element& scope, const std::wstring& name) const;
    bool focused() const;
    std::vector<Element> enumerate(const Element& scope, Control control) const;
    std::optional<Locator> describe(const Element& scope, const Element& element, Control control) const;
    Element buttonAt(POINT point) const;
    static std::wstring selectedName(const Element& element);
    static bool sensitive(const Element& element);
    static bool visible(const Element& element);
    static bool checked(const Element& element);

    static std::wstring name(const Element& element);
    static std::wstring value(const Element& element);
    static bool selected(const Element& element);
    static void focus(const Element& element, bool& dispatched);
    static void setValue(const Element& element, const std::wstring& value, bool& dispatched);
    static void select(const Element& element, bool& dispatched);
    static void invoke(const Element& element, bool& dispatched);
    static void setChecked(const Element& element, bool checked, bool& dispatched);
    static void canAct(Action action, const Element& element);

private:
    Element unique(const Element& parent, PROPERTYID property, const std::wstring& value,
                   CONTROLTYPEID controlType) const;
    const DWORD processId_;
    const Profile profile_;
    const Handle process_;
    Microsoft::WRL::ComPtr<IUIAutomation> automation_;
    HWND boundWindow_{};
    std::optional<DesktopApplication> application_;
    bool allowOwned_{};
};

HWND parseWindowHandle(const json::JsonObject& body);

} // namespace lingxi
