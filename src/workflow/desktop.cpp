#include "workflow/desktop.hpp"

#include <filesystem>
#include <set>

namespace lingxi {
namespace {

Locator parseLocator(const json::JsonObject& object, Control expected, std::wstring_view type) {
    json::fields(object, {L"type", L"automationId", L"name", L"expectedName"});
    const bool byId = object.HasKey(L"automationId");
    if (json::string(object, L"type") != type || byId == object.HasKey(L"name")) {
        throw json::Invalid("invalidDesktopLocator");
    }
    if (object.HasKey(L"expectedName") && (!byId || (expected != Control::button && expected != Control::checkbox))) {
        throw json::Invalid("invalidDesktopLocator");
    }
    if (!byId) return {{}, expected, json::string(object, L"name", 256)};
    return {json::string(object, L"automationId", 256), expected, {},
        object.HasKey(L"expectedName") ? json::string(object, L"expectedName", 256) : std::wstring{}};
}

} // namespace

DesktopApplication parseDesktopApplication(const json::JsonObject& value) {
    json::fields(value, {L"image", L"className"});
    DesktopApplication application{json::string(value, L"image", 32767), json::string(value, L"className", 256)};
    if (!std::filesystem::path(application.image).is_absolute()) {
        throw json::Invalid("invalidApplicationPath");
    }
    return application;
}

Workflow parseDesktopWorkflow(const json::JsonObject& definition, const json::JsonObject& parameters) {
    using namespace std::chrono_literals;
    json::fields(definition, {L"schemaVersion", L"versionId", L"window", L"application", L"steps"});
    json::integer(definition, L"schemaVersion", 1, 1);
    if (json::string(definition, L"window") != L"desktop-window") {
        throw json::Invalid("invalidDesktopWorkflow");
    }
    Workflow workflow{json::identifier(definition, L"versionId"), {}, {}, {}, Profile::desktop,
        parseDesktopApplication(definition.GetNamedObject(L"application"))};
    const auto items = definition.GetNamedArray(L"steps");
    if (items.Size() == 0 || items.Size() > 60) {
        throw json::Invalid("invalidDesktopSequence");
    }
    workflow.steps.push_back({L"focus-window", Action::focusWindow, {}, {}, Check::windowFocused, {}, 4s});
    std::set<std::wstring> ids{L"focus-window"};
    std::set<std::wstring> parametersUsed;
    for (const auto& value : items) {
        const auto item = value.GetObject();
        const auto action = json::string(item, L"action");
        const auto id = json::identifier(item, L"id");
        if (!ids.insert(id).second) {
            throw json::Invalid("duplicateStep");
        }
        const bool visual = action == L"visualClick";
        if (workflow.steps.size() == 1) workflow.visual = visual;
        if (visual != workflow.visual) throw json::Invalid("mixedVisualWorkflow");
        if (visual) {
            json::fields(item, {L"id", L"action", L"visual"});
            if (items.Size() > maxVisualSteps) throw json::Invalid("tooManyVisualSteps");
            auto click = parseVisualClick(item.GetNamedObject(L"visual"));
            const auto& previous = workflow.steps.back().visual;
            if (previous && (previous->width != click.width || previous->height != click.height ||
                !matches(previous->after, click.before))) throw json::Invalid("unverifiedVisualSequence");
            workflow.steps.push_back({id, Action::visualClick, {}, {}, Check::visualChanged, {}, 6s,
                false, false, {}, std::move(click)});
            continue;
        }
        const auto target = item.GetNamedObject(L"target");
        if (action == L"setValue" || action == L"selectItem") {
            json::fields(item, {L"id", L"action", L"target", L"parameter", L"kind"});
            const auto parameter = json::identifier(item, L"parameter");
            if (!parametersUsed.insert(parameter).second) {
                throw json::Invalid("duplicateParameter");
            }
            const bool edit = action == L"setValue";
            auto locator = parseLocator(target, edit ? Control::edit : Control::list, edit ? L"edit" : L"list");
            if (locator.automationId.empty()) throw json::Invalid("unstableInputLocator");
            auto data = json::string(parameters, json::hstring(parameter), 1000);
            if (item.HasKey(L"kind") && (!edit || json::string(item, L"kind") != L"integer" ||
                data.find_first_not_of(L"0123456789") != std::wstring::npos)) {
                throw json::Invalid("invalidIntegerParameter");
            }
            workflow.steps.push_back({id, edit ? Action::setValue : Action::selectItem,
                std::move(locator), std::move(data), edit ? Check::valueEquals : Check::itemSelected, {}, 4s});
        } else if (action == L"toggle") {
            json::fields(item, {L"id", L"action", L"target", L"checked"});
            workflow.steps.push_back({id, Action::toggle, parseLocator(target, Control::checkbox, L"checkbox"),
                item.GetNamedBoolean(L"checked") ? L"on" : L"off", Check::toggleState, {}, 4s});
        } else if (action == L"readText") {
            json::fields(item, {L"id", L"action", L"target", L"contains"});
            auto expected = item.HasKey(L"contains") ? json::string(item, L"contains", 128) : std::wstring{};
            if (item.HasKey(L"contains") && expected.find_first_not_of(L" \r\n\t") == std::wstring::npos) {
                throw json::Invalid("missingSuccessCondition");
            }
            workflow.steps.push_back({id, Action::readText, parseLocator(target, Control::text, L"text"),
                {}, Check::textRead, {}, 5s, false, false, std::move(expected)});
        } else if (action == L"invoke") {
            json::fields(item, {L"id", L"action", L"target", L"observation", L"contains"});
            auto expected = json::string(item, L"contains", 128);
            if (expected.find_first_not_of(L" \r\n\t") == std::wstring::npos) {
                throw json::Invalid("missingSuccessCondition");
            }
            auto observation = parseLocator(item.GetNamedObject(L"observation"), Control::text, L"text");
            if (observation.automationId.empty()) throw json::Invalid("unstableObservation");
            workflow.steps.push_back({id, Action::invoke, parseLocator(target, Control::button, L"button"),
                {}, Check::desktopText, std::move(observation), 7s,
                false, false, std::move(expected)});
        } else {
            throw json::Invalid("unsupportedDesktopAction");
        }
    }
    for (const auto& entry : parameters) {
        if (!parametersUsed.contains(std::wstring(entry.Key()))) {
            throw json::Invalid("unusedDesktopParameter");
        }
    }
    return workflow;
}

json::JsonObject serializeLocator(const Locator& locator) {
    json::JsonObject result;
    const wchar_t* type = L"text";
    switch (locator.control) {
    case Control::edit: type = L"edit"; break;
    case Control::list: type = L"list"; break;
    case Control::button: type = L"button"; break;
    case Control::checkbox: type = L"checkbox"; break;
    case Control::listItem: type = L"listItem"; break;
    case Control::text: break;
    }
    json::put(result, L"type", type);
    if (locator.automationId.empty()) {
        json::put(result, L"name", locator.name);
    } else {
        json::put(result, L"automationId", locator.automationId);
    }
    if (!locator.expectedName.empty()) json::put(result, L"expectedName", locator.expectedName);
    return result;
}

} // namespace lingxi
