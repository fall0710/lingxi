#include "worker/desktop_capture.hpp"

#include "automation/windows/uia.hpp"
#include "workflow/desktop.hpp"

#include <climits>
#include <map>
#include <set>

namespace lingxi {
namespace {

using namespace std::chrono_literals;

struct Sample {
    Locator locator;
    std::wstring label;
    size_t digest{};
    std::optional<bool> checked{};
};

using Snapshot = std::map<std::wstring, Sample>;

std::wstring key(const Locator& locator) {
    return std::to_wstring(static_cast<int>(locator.control)) + L":" +
        (locator.automationId.empty() ? L"name:" + locator.name : L"id:" + locator.automationId);
}

Snapshot sample(ScopedUia& ui, const Element& root, std::initializer_list<Control> types) {
    Snapshot result;
    for (const auto type : types) {
        for (const auto& control : ui.enumerate(root, type)) {
            try {
                if (!ScopedUia::visible(control) || ScopedUia::sensitive(control)) continue;
                const auto locator = ui.describe(root, control, type);
                if (!locator || (type != Control::checkbox && locator->automationId.empty())) continue;
                if (type == Control::checkbox) {
                    ScopedUia::canAct(Action::toggle, control);
                    const bool checked = ScopedUia::checked(control);
                    result.emplace(key(*locator), Sample{*locator, ScopedUia::name(control), checked ? 1u : 0u, checked});
                    continue;
                }
                const auto controlLabel = locator->automationId;
                const auto text = type == Control::edit ? ScopedUia::value(control) :
                    type == Control::list ? ScopedUia::selectedName(control) : ScopedUia::name(control);
                result.emplace(key(*locator), Sample{*locator, controlLabel, std::hash<std::wstring>{}(text)});
            } catch (const AutomationError&) {
                // Controls without the relevant readable pattern cannot participate.
            }
        }
    }
    return result;
}

struct CapturedStep {
    std::wstring action;
    Locator target;
    std::wstring label;
    std::vector<Locator> observations{};
    std::optional<bool> checked{};
};

struct PendingButton {
    size_t step;
    Snapshot baseline;
    Clock::time_point expires;
    std::set<std::wstring> found{};
};

struct PressedButton {
    Locator locator;
    std::wstring label;
    Snapshot baseline;
};

void collectObservations(std::vector<CapturedStep>& steps, PendingButton& pending, const Snapshot& texts) {
    for (const auto& [id, state] : texts) {
        const auto before = pending.baseline.find(id);
        if (before != pending.baseline.end() && before->second.digest != state.digest &&
            pending.found.insert(id).second && pending.found.size() <= 12) {
            steps[pending.step].observations.push_back(state.locator);
        }
    }
}

json::JsonArray toJson(const std::vector<CapturedStep>& recorded) {
    json::JsonArray steps;
    for (const auto& step : recorded) {
        json::JsonObject value;
        json::put(value, L"action", step.action);
        json::put(value, L"label", step.label.substr(0, 100));
        value.Insert(L"target", serializeLocator(step.target));
        json::JsonArray observations;
        for (const auto& locator : step.observations) observations.Append(serializeLocator(locator));
        value.Insert(L"observations", observations);
        if (step.checked.has_value()) value.Insert(L"checked", json::JsonValue::CreateBooleanValue(*step.checked));
        steps.Append(value);
    }
    return steps;
}

} // namespace

void captureDesktop(InputChannel& input, const Request& request) {
    const auto& body = request.body;
    json::fields(body, {L"schemaVersion", L"requestId", L"command", L"sessionId", L"processId", L"windowHandle", L"application"});
    const auto session = json::identifier(body, L"sessionId");
    const auto handle = parseWindowHandle(body);
    const auto pid = static_cast<DWORD>(json::integer(body, L"processId", 1, INT_MAX));
    const auto application = parseDesktopApplication(body.GetNamedObject(L"application"));
    const auto event = [&](std::wstring_view name) {
        auto value = Output::event(name, request.id);
        json::put(value, L"sessionId", session);
        return value;
    };
    std::vector<CapturedStep> steps;
    const auto finish = [&](std::string_view code) {
        auto result = event(L"desktopCaptured");
        json::put(result, L"code", winrt::to_hstring(code));
        result.Insert(L"steps", toJson(steps));
        Output::send(result);
    };

    try {
        ScopedUia ui(pid, handle, application);
        auto root = ui.window();
        auto inputs = sample(ui, root, {Control::edit, Control::list, Control::checkbox});
        auto texts = sample(ui, root, {Control::text});
        std::set<std::wstring> openInputs;
        std::optional<PendingButton> pending;
        std::optional<PressedButton> pressed;
        bool wasDown = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        auto sampleAt = Clock::now();
        bool releasedSinceBinding = !wasDown;
        bool targetVisited = GetForegroundWindow() == handle;
        Output::send(event(L"desktopCaptureReady"));
        const auto deadline = Clock::now() + 10min;
        while (Clock::now() < deadline) {
            if (const auto line = input.takeUntil(Clock::now() + 13ms)) {
                if (const auto next = Request::read(*line)) {
                    if (next->command == L"stopCapture" &&
                        next->body.GetNamedString(L"sessionId", L"") == session) {
                        if (pending && Clock::now() < pending->expires) {
                            collectObservations(steps, *pending, sample(ui, ui.window(), {Control::text}));
                        }
                        finish(steps.empty() ? (targetVisited ? "noSupportedChanges" : "targetNeverActive") : "ok");
                        return;
                    }
                    Output::reject(next->id, "busy");
                }
            } else if (input.disconnected()) {
                return;
            }
            const bool down = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
            if (!down) releasedSinceBinding = true;
            const bool inTarget = GetForegroundWindow() == handle;
            targetVisited |= inTarget;
            const bool pressStarted = inTarget && releasedSinceBinding && down && !wasDown;
            auto baselineBeforePress = pressStarted ? texts : Snapshot{};
            if (inTarget && (Clock::now() >= sampleAt || pressStarted)) {
                root = ui.window();
                auto current = sample(ui, root, {Control::edit, Control::list, Control::checkbox});
                for (const auto& [id, state] : current) {
                    const auto previous = inputs.find(id);
                    if (previous == inputs.end() || previous->second.digest == state.digest) continue;
                    if (state.checked.has_value()) {
                        steps.push_back({L"toggle", state.locator, state.label, {}, state.checked});
                    } else if (openInputs.insert(id).second) {
                        steps.push_back({state.locator.control == Control::edit ? L"setValue" : L"selectItem",
                            state.locator, state.label});
                    }
                }
                inputs = std::move(current);
                texts = sample(ui, root, {Control::text});
                if (pending) {
                    collectObservations(steps, *pending, texts);
                    if (Clock::now() >= pending->expires) pending.reset();
                }
                sampleAt = Clock::now() + 40ms;
            }
            if (pressStarted) {
                POINT pointer{};
                if (GetCursorPos(&pointer)) {
                    if (const auto button = ui.buttonAt(pointer)) {
                        root = ui.window();
                        if (const auto locator = ui.describe(root, button, Control::button)) {
                            pressed = PressedButton{*locator, ScopedUia::name(button), std::move(baselineBeforePress)};
                        }
                    }
                }
            }
            if (wasDown && !down && pressed) {
                POINT pointer{};
                if (inTarget && GetCursorPos(&pointer)) {
                    if (const auto button = ui.buttonAt(pointer)) {
                        root = ui.window();
                        if (const auto locator = ui.describe(root, button, Control::button);
                            locator && key(*locator) == key(pressed->locator)) {
                            steps.push_back({L"invoke", pressed->locator, pressed->label});
                            pending = PendingButton{steps.size() - 1, std::move(pressed->baseline), Clock::now() + 4s};
                            openInputs.clear();
                        }
                    }
                }
                pressed.reset();
            }
            wasDown = down;
            if (steps.size() > 60) {
                finish("tooManySteps");
                return;
            }
        }
        finish("recordingTimedOut");
    } catch (const AutomationError& error) {
        finish(error.what());
    }
}

} // namespace lingxi
