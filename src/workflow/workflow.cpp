#include "workflow/workflow.hpp"

#include <array>
#include <set>

namespace lingxi {
namespace {

template <typename T, size_t N>
T parseEnum(const std::wstring& value, const std::array<std::pair<std::wstring_view, T>, N>& choices,
            const char* error) {
    for (const auto& [name, item] : choices) {
        if (name == value) {
            return item;
        }
    }
    throw json::Invalid(error);
}

using namespace std::literals;
constexpr std::array actions{
    std::pair{L"focusWindow"sv, Action::focusWindow}, std::pair{L"setValue"sv, Action::setValue},
    std::pair{L"selectItem"sv, Action::selectItem}, std::pair{L"invoke"sv, Action::invoke},
    std::pair{L"waitFor"sv, Action::waitFor}, std::pair{L"verifyArtifact"sv, Action::verifyArtifact},
};
constexpr std::array checks{
    std::pair{L"windowFocused"sv, Check::windowFocused}, std::pair{L"valueEquals"sv, Check::valueEquals},
    std::pair{L"itemSelected"sv, Check::itemSelected}, std::pair{L"freshResult"sv, Check::freshResult},
    std::pair{L"exportCompleted"sv, Check::exportCompleted}, std::pair{L"artifactMatches"sv, Check::artifactMatches},
};
constexpr std::array controls{
    std::pair{L"Edit"sv, Control::edit}, std::pair{L"List"sv, Control::list},
    std::pair{L"Button"sv, Control::button}, std::pair{L"Text"sv, Control::text},
};

struct StepContract {
    Action action;
    Check check;
    std::optional<Control> target{};
    std::wstring_view targetId{};
    std::wstring_view parameter{};
    std::wstring_view observationId{};
    bool requiresFreshResult{};
    bool recovery{};
};

// The native fixture profile validates the exact sequence for this report format.
constexpr std::array profile{
    StepContract{Action::focusWindow, Check::windowFocused},
    StepContract{Action::setValue, Check::valueEquals, Control::edit, L"1001", L"reportDate"},
    StepContract{Action::selectItem, Check::itemSelected, Control::list, L"1002", L"region"},
    StepContract{Action::invoke, Check::freshResult, Control::button, L"1003", {}, L"1004"},
    StepContract{Action::waitFor, Check::freshResult, {}, {}, {}, L"1004"},
    StepContract{Action::invoke, Check::exportCompleted, Control::button, L"1005", {}, L"1006", true, true},
    StepContract{Action::verifyArtifact, Check::artifactMatches},
};

Locator parseLocator(const json::JsonObject& object, Control expected, std::wstring_view expectedId) {
    json::fields(object, {L"automationId", L"controlType"});
    const auto control = parseEnum(json::string(object, L"controlType"), controls, "unknownControlType");
    const auto automationId = json::string(object, L"automationId", 80);
    if (control != expected || automationId != expectedId) {
        throw json::Invalid("unexpectedFixtureLocator");
    }
    return {automationId, control};
}

bool isDate(std::wstring_view date) {
    if (date.size() != 10 || date[4] != L'-' || date[7] != L'-') {
        return false;
    }
    for (size_t index = 0; index < date.size(); ++index) {
        if (index != 4 && index != 7 && (date[index] < L'0' || date[index] > L'9')) {
            return false;
        }
    }
    const int year = std::stoi(std::wstring(date.substr(0, 4)));
    const auto month = static_cast<unsigned>(std::stoi(std::wstring(date.substr(5, 2))));
    const auto day = static_cast<unsigned>(std::stoi(std::wstring(date.substr(8, 2))));
    return year > 0 && std::chrono::year_month_day{
        std::chrono::year(year), std::chrono::month(month), std::chrono::day(day),
    }.ok();
}

Step parseStep(const json::JsonObject& object, const StepContract& contract,
               const Workflow& workflow) {
    json::fields(object, {L"id", L"action", L"target", L"value", L"precondition",
                          L"expect", L"timeoutMs", L"onFailure"});
    Step result;
    result.id = json::identifier(object, L"id");
    result.action = parseEnum(json::string(object, L"action"), actions, "unknownAction");
    result.timeout = std::chrono::milliseconds(json::integer(object, L"timeoutMs", 1, 10000));
    const auto precondition = object.GetNamedObject(L"precondition");
    json::fields(precondition, {L"type"});
    result.requiresFreshResult = contract.requiresFreshResult;
    if (json::string(precondition, L"type") != (contract.requiresFreshResult ? L"freshResult" : L"windowReady")) {
        throw json::Invalid("invalidPrecondition");
    }
    const auto expect = object.GetNamedObject(L"expect");
    json::fields(expect, {L"type", L"target"});
    result.expect = parseEnum(json::string(expect, L"type"), checks, "unknownExpectation");
    const bool hasParameter = !contract.parameter.empty();
    const bool hasObservation = !contract.observationId.empty();
    if (result.action != contract.action || result.expect != contract.check ||
        object.HasKey(L"target") != contract.target.has_value() ||
        object.HasKey(L"value") != hasParameter ||
        expect.HasKey(L"target") != hasObservation) {
        throw json::Invalid("invalidStepContract");
    }
    if (contract.target) {
        result.target = parseLocator(object.GetNamedObject(L"target"), *contract.target, contract.targetId);
    }
    if (hasObservation) {
        result.observation = parseLocator(expect.GetNamedObject(L"target"), Control::text, contract.observationId);
    }
    if (hasParameter) {
        const auto binding = object.GetNamedObject(L"value");
        json::fields(binding, {L"parameter"});
        if (json::string(binding, L"parameter") != contract.parameter) {
            throw json::Invalid("invalidParameterReference");
        }
        result.value = contract.parameter == L"reportDate" ? workflow.reportDate : workflow.region;
    }
    if (object.HasKey(L"onFailure")) {
        const auto failure = object.GetNamedObject(L"onFailure");
        json::fields(failure, {L"type"});
        const auto type = json::string(failure, L"type");
        result.verifyArtifactOnFailure = contract.recovery && type == L"verifyArtifact";
        if (type != L"pause" && !result.verifyArtifactOnFailure) {
            throw json::Invalid("invalidFailurePolicy");
        }
    }
    return result;
}

} // namespace

Workflow parseWorkflow(const json::JsonObject& definition, const json::JsonObject& parameters) {
    json::fields(definition, {L"schemaVersion", L"versionId", L"window", L"parameters", L"steps"});
    json::integer(definition, L"schemaVersion", 1, 1);
    if (json::string(definition, L"window") != L"report-window") {
        throw json::Invalid("unsupportedWindow");
    }
    json::fields(parameters, {L"reportDate", L"region"});
    Workflow workflow{json::identifier(definition, L"versionId"), json::string(parameters, L"reportDate"),
                      json::string(parameters, L"region"), {}};
    const auto definitions = definition.GetNamedObject(L"parameters");
    json::fields(definitions, {L"reportDate", L"region"});
    const auto date = definitions.GetNamedObject(L"reportDate");
    const auto region = definitions.GetNamedObject(L"region");
    json::fields(date, {L"type"});
    json::fields(region, {L"type", L"values"});
    if (json::string(date, L"type") != L"date" || !isDate(workflow.reportDate) ||
        json::string(region, L"type") != L"enum") {
        throw json::Invalid("invalidParameters");
    }
    std::set<std::wstring> choices;
    for (const auto& item : region.GetNamedArray(L"values")) {
        const std::wstring value(item.GetString());
        if ((value != L"华东" && value != L"华南") || !choices.insert(value).second) {
            throw json::Invalid("invalidRegionDefinition");
        }
    }
    if (!choices.contains(workflow.region)) {
        throw json::Invalid("invalidRegion");
    }

    const auto steps = definition.GetNamedArray(L"steps");
    if (steps.Size() != profile.size()) {
        throw json::Invalid("invalidFixtureSequence");
    }
    std::set<std::wstring> ids;
    for (uint32_t index = 0; index < steps.Size(); ++index) {
        auto step = parseStep(steps.GetObjectAt(index), profile[index], workflow);
        if (!ids.insert(step.id).second) {
            throw json::Invalid("duplicateStepId");
        }
        workflow.steps.push_back(std::move(step));
    }
    return workflow;
}

} // namespace lingxi
