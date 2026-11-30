#pragma once

#include "automation/windows/uia.hpp"
#include "automation/windows/window_identity.hpp"

#include <map>

namespace lingxi::desktop_skill {

struct Target {
    std::wstring image;
    std::wstring className;
    std::wstring title;
    HWND window{};
    DWORD processId{};
    std::wstring ownerClassName;
};

struct Result {
    std::wstring_view status;
    std::wstring value;
    std::wstring reason;
};

Target parseTarget(const json::JsonObject& value, bool recording = false);
json::JsonObject describeTarget(const WindowIdentity& identity, std::wstring_view ownerClassName = {});
std::optional<WindowIdentity> verifyTarget(HWND window, const Target& target);
Result execute(const Target& target, std::wstring_view action, const json::IJsonValue& locator,
               const json::IJsonValue& value, bool foreground, bool approved);

bool possibleSubmitLabel(std::wstring_view label);
std::wstring readStatusText(const Element& element);
std::wstring readEditText(ScopedUia& ui, const Element& owner, const std::wstring& automationId);
using SelectionStates = std::map<std::wstring, bool>;
SelectionStates readSelectionStates(ScopedUia& ui, const Element& owner, DWORD pid);

std::optional<json::JsonObject> controlAt(HWND root, DWORD pid, const POINT* point, bool requireEdit,
                                         std::wstring& label, HWND native = nullptr, bool allowOwned = false);

} // namespace lingxi::desktop_skill
