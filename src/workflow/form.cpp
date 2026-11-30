#include "workflow/form.hpp"

#include <set>

namespace lingxi {
namespace {

void checkField(std::wstring_view key, const std::wstring& value) {
    if (value.find_first_of(L"\r\n\t") != std::wstring::npos ||
        value.find_first_not_of(L" ") == std::wstring::npos) {
        throw json::Invalid("invalidFormValue");
    }
    if (key == L"email") {
        const auto separator = value.find(L'@');
        if (separator == 0 || separator == std::wstring::npos || value.find(L'@', separator + 1) != std::wstring::npos ||
            value.find(L'.', separator + 2) >= value.size() - 1 || value.find(L' ') != std::wstring::npos) {
            throw json::Invalid("invalidEmail");
        }
    }
    if (key == L"phone") {
        const auto digits = std::count_if(value.begin(), value.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; });
        if (digits < 7 || digits > 15 || value.find_first_not_of(L"+0123456789 ()-") != std::wstring::npos) {
            throw json::Invalid("invalidPhone");
        }
    }
}

} // namespace

Workflow parseResumeWorkflow(const json::JsonObject& definition, const json::JsonObject& parameters) {
    using namespace std::chrono_literals;
    json::fields(definition, {L"schemaVersion", L"versionId", L"window", L"steps"});
    json::integer(definition, L"schemaVersion", 1, 1);
    if (json::string(definition, L"window") != L"resume-window") {
        throw json::Invalid("wrongFormProfile");
    }
    json::fields(parameters, {L"name", L"email", L"phone"});
    Workflow workflow{json::identifier(definition, L"versionId"), {}, {}, {}, Profile::resume};
    auto steps = definition.GetNamedArray(L"steps");
    if (steps.Size() != resumeFields.size() + 1 || steps.GetStringAt(steps.Size() - 1) != L"submit") {
        throw json::Invalid("incompleteFormWorkflow");
    }
    workflow.steps.push_back({L"focus-form", Action::focusWindow, {}, {}, Check::windowFocused, {}, 3000ms});
    std::set<std::wstring> seen;
    for (uint32_t index = 0; index + 1 < steps.Size(); ++index) {
        const std::wstring key(steps.GetStringAt(index));
        const auto field = std::ranges::find(resumeFields, key, &FormField::key);
        if (field == resumeFields.end() || !seen.insert(key).second) {
            throw json::Invalid("invalidFormField");
        }
        auto value = json::string(parameters, json::hstring(key), field->maximumLength);
        checkField(key, value);
        workflow.steps.push_back({L"fill-" + key, Action::setValue, Locator{std::wstring(field->automationId), Control::edit},
                                  std::move(value), Check::valueEquals, {}, 3000ms});
    }
    workflow.steps.push_back({L"submit-form", Action::invoke, resumeSubmit, {}, Check::formSubmitted, resumeStatus, 3000ms});
    return workflow;
}

} // namespace lingxi
