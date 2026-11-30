#pragma once

#include "workflow/workflow.hpp"

#include <array>

namespace lingxi {

struct FormField {
    std::wstring_view key;
    std::wstring_view automationId;
    size_t maximumLength;
};

// A profile supplies the semantic fields and success signal for one supported target.
inline constexpr std::array resumeFields{
    FormField{L"name", L"2101", 80},
    FormField{L"email", L"2102", 120},
    FormField{L"phone", L"2103", 32},
};
inline const Locator resumeSubmit{L"2104", Control::button};
inline const Locator resumeStatus{L"2105", Control::text};

Workflow parseResumeWorkflow(const json::JsonObject& definition, const json::JsonObject& parameters);

} // namespace lingxi
