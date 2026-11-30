#include "worker/desktop_inspect.hpp"

#include "automation/windows/uia.hpp"
#include "workflow/desktop.hpp"

#include <climits>
#include <cmath>

namespace lingxi {
namespace {

struct Label {
    std::wstring value;
    RECT bounds{};
};

std::wstring plainLabel(std::wstring value) {
    const auto begin = value.find_first_not_of(L" \r\n\t");
    if (begin == std::wstring::npos) return {};
    const auto end = value.find_last_not_of(L" \r\n\t:：");
    if (end == std::wstring::npos || end < begin || end - begin >= 80) return {};
    value = value.substr(begin, end - begin + 1);
    return value.find_first_of(L"\r\n\t") == std::wstring::npos ? value : std::wstring{};
}

std::wstring associatedLabel(const ScopedUia& ui, const Element& root, const Element& element) {
    Element label;
    if (FAILED(element->get_CurrentLabeledBy(&label)) || !label) return {};
    int labelPid{}, inputPid{};
    if (FAILED(label->get_CurrentProcessId(&labelPid)) || FAILED(element->get_CurrentProcessId(&inputPid)) ||
        labelPid != inputPid || !ui.describe(root, label, Control::text) || !ScopedUia::visible(label) || ScopedUia::sensitive(label)) {
        return {};
    }
    return plainLabel(ScopedUia::name(label));
}

std::wstring nearbyLabel(const Element& element, const std::vector<Label>& labels) {
    RECT field{};
    if (FAILED(element->get_CurrentBoundingRectangle(&field))) return {};
    const int height = static_cast<int>(field.bottom - field.top);
    if (height <= 0) return {};
    int best = INT_MAX;
    std::wstring value;
    for (const auto& label : labels) {
        const auto& bounds = label.bounds;
        const int above = static_cast<int>(field.top - bounds.bottom);
        const int left = static_cast<int>(field.left - bounds.right);
        const int yOverlap = static_cast<int>(std::min(field.bottom, bounds.bottom) - std::max(field.top, bounds.top));
        const int xAlignment = std::abs(static_cast<int>(field.left - bounds.left));
        int cost = INT_MAX;
        if (above >= 0 && above <= 36 && xAlignment <= 28) {
            cost = above * 3 + xAlignment;
        }
        if (left >= 0 && left <= 110 && yOverlap > 0) {
            const int centerDistance = std::abs(static_cast<int>((field.top + field.bottom) - (bounds.top + bounds.bottom))) / 2;
            cost = std::min(cost, left * 2 + centerDistance);
        }
        if (cost < best) {
            value = label.value;
            best = cost;
        } else if (cost == best && value != label.value) {
            value.clear();
        }
    }
    return value;
}

bool selectable(const Element& element) {
    VARIANT value{};
    const auto status = element->GetCurrentPropertyValue(UIA_IsSelectionPatternAvailablePropertyId, &value);
    const bool result = SUCCEEDED(status) && value.vt == VT_BOOL && value.boolVal == VARIANT_TRUE;
    VariantClear(&value);
    return result;
}

bool listOptions(const ScopedUia& ui, const Element& list, json::JsonObject& control) {
    const auto current = ScopedUia::selectedName(list);
    json::JsonArray options;
    for (const auto& item : ui.enumerate(list, Control::listItem)) {
        if (options.Size() >= 14) break;
        try {
            if (ScopedUia::sensitive(item)) continue;
            const auto label = ScopedUia::name(item);
            if (label.empty() || label.size() > 256) continue;
            const auto unique = ui.listItem(list, label);
            ScopedUia::canAct(Action::selectItem, unique);
            const auto id = L"o" + std::to_wstring(options.Size() + 1);
            json::JsonObject option;
            json::put(option, L"id", id);
            json::put(option, L"label", label);
            if (current == label) json::put(control, L"selectedId", id);
            options.Append(option);
        } catch (const AutomationError&) {
            // Keep ambiguous or unsupported choices out of the snapshot.
        }
    }
    control.Insert(L"options", options);
    return options.Size() != 0;
}

std::optional<json::JsonObject> observedControl(const ScopedUia& ui, const Element& root,
                                                const Element& element, Control type) {
    if (!ScopedUia::visible(element) || ScopedUia::sensitive(element)) return std::nullopt;
    auto locator = ui.describe(root, element, type);
    if (!locator) return std::nullopt;
    auto label = ScopedUia::name(element);
    if (label.size() > 400) return std::nullopt;
    json::JsonObject control;
    const wchar_t* role{};
    switch (type) {
    case Control::list:
        if (locator->automationId.empty() || !listOptions(ui, element, control)) return std::nullopt;
        role = L"list";
        if (label.empty()) label = L"Selection list";
        break;
    case Control::checkbox:
        ScopedUia::canAct(Action::toggle, element);
        role = L"toggle";
        control.Insert(L"checked", json::JsonValue::CreateBooleanValue(ScopedUia::checked(element)));
        break;
    case Control::button:
        ScopedUia::canAct(Action::invoke, element);
        role = L"button";
        break;
    case Control::text:
        role = L"text";
        break;
    default:
        return std::nullopt;
    }
    // Keep both the stable selector and the name reviewed by the user.
    if (type == Control::button || type == Control::checkbox) {
        if (locator->automationId.empty() || label.empty() || label.size() > 256) return std::nullopt;
        locator->expectedName = label;
    }
    if (label.empty()) return std::nullopt;
    json::put(control, L"role", role);
    json::put(control, L"label", label);
    control.Insert(L"target", serializeLocator(*locator));
    return control;
}

bool acceptsInteger(const Element& element, DWORD expectedPid) {
    UIA_HWND native{};
    if (FAILED(element->get_CurrentNativeWindowHandle(&native)) || !native) return false;
    const auto window = static_cast<HWND>(native);
    DWORD pid{};
    wchar_t type[64]{};
    if (!GetWindowThreadProcessId(window, &pid) || pid != expectedPid ||
        !GetClassNameW(window, type, static_cast<int>(std::size(type)))) return false;
    return CompareStringOrdinal(type, -1, L"Edit", -1, TRUE) == CSTR_EQUAL &&
        (GetWindowLongPtrW(window, GWL_STYLE) & ES_NUMBER) != 0;
}

} // namespace

void inspectDesktop(const Request& request) {
    const auto& body = request.body;
    json::fields(body, {L"schemaVersion", L"requestId", L"command", L"sessionId", L"processId", L"windowHandle", L"application"});
    const auto session = json::identifier(body, L"sessionId");
    const auto handle = parseWindowHandle(body);
    const auto pid = static_cast<DWORD>(json::integer(body, L"processId", 1, INT_MAX));
    const auto application = parseDesktopApplication(body.GetNamedObject(L"application"));
    auto result = Output::event(L"desktopInspected", request.id);
    json::put(result, L"sessionId", session);
    json::JsonArray fields;
    try {
        ScopedUia ui(pid, handle, application);
        const auto root = ui.window();
        const auto texts = ui.enumerate(root, Control::text);
        std::vector<Label> labels;
        for (const auto& element : texts) {
            RECT rect{};
            if (!ScopedUia::visible(element) || FAILED(element->get_CurrentBoundingRectangle(&rect)) || ScopedUia::sensitive(element)) continue;
            const auto label = plainLabel(ScopedUia::name(element));
            if (!label.empty()) labels.push_back({label, rect});
        }
        for (const auto type : {Control::edit, Control::list}) {
            for (const auto& element : ui.enumerate(root, type)) {
                if (fields.Size() == 60) break;
                try {
                    BOOL enabled = FALSE;
                    if (!ScopedUia::visible(element) || FAILED(element->get_CurrentIsEnabled(&enabled)) || !enabled ||
                        ScopedUia::sensitive(element)) continue;
                    const auto locator = ui.describe(root, element, type);
                    if (!locator || locator->automationId.empty()) continue;
                    if (type == Control::edit) {
                        ScopedUia::canAct(Action::setValue, element);
                    } else if (!selectable(element)) {
                        continue;
                    }
                    auto label = associatedLabel(ui, root, element);
                    if (label.empty()) label = nearbyLabel(element, labels);
                    if (label.empty()) continue;
                    json::JsonObject field;
                    json::put(field, L"action", type == Control::edit ? L"setValue" : L"selectItem");
                    json::put(field, L"kind", type == Control::list ? L"choice" :
                        acceptsInteger(element, pid) ? L"integer" : L"text");
                    json::put(field, L"label", label);
                    field.Insert(L"target", serializeLocator(*locator));
                    fields.Append(field);
                } catch (const AutomationError&) {
                    // Unsupported fields stay out of the fill plan.
                }
            }
        }
        json::put(result, L"code", fields.Size() > 0 ? L"ok" : L"noSupportedFields");
    } catch (const AutomationError& error) {
        json::put(result, L"code", winrt::to_hstring(error.what()));
    }
    result.Insert(L"fields", fields);
    Output::send(result);
}

void observeDesktop(const Request& request) {
    const auto& body = request.body;
    json::fields(body, {L"schemaVersion", L"requestId", L"command", L"sessionId", L"processId", L"windowHandle", L"application"});
    const auto session = json::identifier(body, L"sessionId");
    const auto handle = parseWindowHandle(body);
    const auto pid = static_cast<DWORD>(json::integer(body, L"processId", 1, INT_MAX));
    const auto application = parseDesktopApplication(body.GetNamedObject(L"application"));
    auto result = Output::event(L"desktopObserved", request.id);
    json::put(result, L"sessionId", session);
    json::JsonArray controls;
    try {
        ScopedUia ui(pid, handle, application);
        const auto root = ui.window();
        const auto protectedControl = [](const Element& element) {
            return ScopedUia::visible(element) && ScopedUia::sensitive(element);
        };
        // A visible credential caption and its value can be different UIA elements.
        if (std::ranges::any_of(ui.enumerate(root, Control::edit), protectedControl) ||
            std::ranges::any_of(ui.enumerate(root, Control::text), protectedControl)) {
            json::put(result, L"code", L"protectedContentVisible");
            Output::send(result);
            return;
        }
        size_t budget = 48 * 1024;
        for (const auto type : {Control::list, Control::checkbox, Control::button, Control::text}) {
            for (const auto& element : ui.enumerate(root, type)) {
                if (controls.Size() == 32) break;
                try {
                    auto control = observedControl(ui, root, element, type);
                    if (!control) continue;
                    json::put(*control, L"id", L"c" + std::to_wstring(controls.Size() + 1));
                    const auto bytes = winrt::to_string(control->Stringify()).size() + 1;
                    if (bytes > budget) continue;
                    budget -= bytes;
                    controls.Append(*control);
                } catch (const AutomationError&) {
                    // Keep the catalog limited to currently resolvable controls.
                }
            }
        }
        json::put(result, L"code", controls.Size() ? L"ok" : L"noSupportedControls");
        result.Insert(L"controls", controls);
    } catch (const AutomationError& error) {
        json::put(result, L"code", winrt::to_hstring(error.what()));
    }
    Output::send(result);
}

} // namespace lingxi
