#include "worker/session.hpp"

#include <climits>
#include <set>

namespace lingxi {
namespace {

using namespace std::chrono_literals;

class Cancelled {};

std::wstring confirmationToken() {
    GUID value{};
    wchar_t token[40]{};
    if (FAILED(CoCreateGuid(&value)) || !StringFromGUID2(value, token, static_cast<int>(std::size(token)))) {
        throw AutomationError("confirmationTokenUnavailable");
    }
    return token;
}

std::optional<int> unsignedField(std::wstring_view value) {
    if (value.empty() || value.size() > 9 ||
        value.find_first_not_of(L"0123456789") != std::wstring_view::npos) {
        return std::nullopt;
    }
    int number = 0;
    for (auto digit : value) {
        number = number * 10 + (digit - L'0');
    }
    return number;
}

int revision(const std::wstring& text) {
    const auto separator = text.find(L'|');
    return separator == std::wstring::npos ? -1 :
        unsignedField(std::wstring_view(text).substr(0, separator)).value_or(-1);
}

} // namespace

Session::Session(InputChannel& input, const Request& request, Workflow workflow)
    : input_(input), requestId_(request.id), sessionId_(json::identifier(request.body, L"sessionId")),
      workflow_(std::move(workflow)),
      processId_(static_cast<DWORD>(json::integer(request.body, L"processId", 1, INT_MAX))) {
    if (workflow_.profile == Profile::report) {
        artifact_.emplace(json::string(request.body, L"artifactDirectory", 32000));
    } else if (workflow_.profile == Profile::desktop) {
        desktopWindow_ = parseWindowHandle(request.body);
    }
}

json::JsonObject Session::event(std::wstring_view type) const {
    auto message = Output::event(type, requestId_);
    json::put(message, L"sessionId", sessionId_);
    return message;
}

void Session::finish(std::wstring_view status) const {
    auto message = event(L"runFinished");
    json::put(message, L"status", status);
    json::put(message, L"lastConfirmedStep", lastConfirmed_);
    Output::send(message);
}

void Session::stepResult(const Step& step, std::wstring_view dispatch, std::wstring_view phase,
                         Clock::time_point start, std::string_view code, int matches) const {
    auto message = event(L"stepResult");
    json::put(message, L"stepId", step.id);
    json::put(message, L"dispatchState", dispatch);
    json::put(message, L"phase", phase);
    json::put(message, L"code", winrt::to_hstring(code));
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start);
    json::put(message, L"elapsedMs", static_cast<double>(elapsed.count()));
    if (matches >= 0) {
        json::put(message, L"matchCount", matches);
    }
    if (queryResult_ && step.action == Action::invoke && step.expect == Check::freshResult && dispatch == L"confirmed") {
        json::put(message, L"resultRevision", queryResult_->revision);
        json::put(message, L"orderCount", queryResult_->count);
    }
    if (step.action == Action::readText && dispatch == L"confirmed") {
        json::put(message, L"observedText", observedText_);
    }
    Output::send(message);
}

bool Session::checkMessage(Clock::time_point deadline, const Step* step, std::wstring_view token) {
    const auto line = input_.takeUntil(deadline);
    if (!line) {
        if (input_.disconnected()) {
            throw Cancelled{};
        }
        return false;
    }
    const auto request = Request::read(*line);
    if (!request) {
        return false;
    }
    try {
        const auto& body = request->body;
        if (request->command == L"cancelRun") {
            json::fields(body, {L"schemaVersion", L"requestId", L"command", L"sessionId"});
            if (json::identifier(body, L"sessionId") == sessionId_) {
                throw Cancelled{};
            }
            Output::reject(request->id, "wrongSession");
        } else if (request->command == L"continueStep") {
            json::fields(body, {L"schemaVersion", L"requestId", L"command", L"sessionId", L"stepId", L"token"});
            if (step && json::identifier(body, L"sessionId") == sessionId_ &&
                json::identifier(body, L"stepId") == step->id && json::string(body, L"token") == token &&
                Clock::now() < deadline) {
                return true;
            }
            Output::reject(request->id, "unexpectedConfirmation");
        } else {
            Output::reject(request->id, "busy");
        }
    } catch (const json::Invalid& error) {
        Output::reject(request->id, error.what());
    } catch (const winrt::hresult_error&) {
        Output::reject(request->id, "invalidJsonMessage");
    }
    return false;
}

void Session::checkPending() {
    // Drain queued cancellation and reject late confirmations before another action.
    for (int index = 0; index < 64; ++index) {
        if (!input_.hasPending()) {
            break;
        }
        checkMessage(Clock::now());
    }
}

std::wstring Session::observe(const Element& scope, const Locator& locator) const {
    const auto element = uia_->locate(scope, locator);
    if (workflow_.profile == Profile::desktop) {
        if (ScopedUia::sensitive(element)) throw AutomationError("sensitiveField");
        if (!ScopedUia::visible(element)) throw AutomationError("controlNotVisible", true);
    }
    return ScopedUia::name(element);
}

std::optional<Session::Result> Session::readResult(const std::wstring& text, int baseline) const {
    const int current = revision(text);
    if (current <= baseline) {
        return std::nullopt;
    }
    const auto expected = std::to_wstring(current) + L"|" + workflow_.reportDate + L"|" + workflow_.region + L"|";
    if (!text.starts_with(expected)) {
        return std::nullopt;
    }
    const auto count = unsignedField(std::wstring_view(text).substr(expected.size()));
    return count ? std::optional<Result>{{current, *count}} : std::nullopt;
}

Element Session::prepare(const Step& step) {
    if (visual_) {
        if (step.visual) visual_->verifyBefore(*step.visual);
        else visual_->requireForeground();
        return {};
    }
    auto scope = uia_->window();
    if (artifact_ && (step.action == Action::focusWindow || step.requiresFreshResult)) {
        const Locator output{L"1007", Control::text};
        if (std::filesystem::path(observe(scope, output)) != artifact_->directory()) {
            throw AutomationError("artifactDirectoryMismatch");
        }
    }
    if (step.observation) {
        const auto element = uia_->locate(scope, *step.observation);
        if (step.expect == Check::desktopText && ScopedUia::sensitive(element)) {
            throw AutomationError("sensitiveField");
        }
    }
    if (step.requiresFreshResult) {
        const auto& dateStep = workflow_.step(ReportStep::date);
        const auto& regionStep = workflow_.step(ReportStep::region);
        const auto region = uia_->locate(scope, *regionStep.target);
        if (!queryResult_ || readResult(observe(scope, *workflow_.step(ReportStep::query).observation), 0) != queryResult_ ||
            ScopedUia::value(uia_->locate(scope, *dateStep.target)) != workflow_.reportDate ||
            !ScopedUia::selected(uia_->listItem(region, workflow_.region))) {
            throw AutomationError("freshResultRequired");
        }
        if (!artifact_->absent()) {
            throw AutomationError("artifactAlreadyExists");
        }
    }
    if (step.expect == Check::formSubmitted) {
        for (const auto& input : workflow_.steps) {
            if (input.action == Action::setValue && ScopedUia::value(uia_->locate(scope, *input.target)) != input.value) {
                throw AutomationError("formInputsChanged");
            }
        }
    } else if (step.expect == Check::desktopText) {
        verifyDesktopInputs(step, scope);
    }
    if (step.target) {
        scope = uia_->locate(scope, *step.target);
        if (workflow_.profile == Profile::desktop && ScopedUia::sensitive(scope)) {
            throw AutomationError("sensitiveField");
        }
        if (workflow_.profile == Profile::desktop && !ScopedUia::visible(scope)) {
            throw AutomationError("controlNotVisible", true);
        }
        if (step.action == Action::selectItem) {
            scope = uia_->listItem(scope, step.value);
            if (workflow_.profile == Profile::desktop && ScopedUia::sensitive(scope)) {
                throw AutomationError("sensitiveField");
            }
        }
    }
    ScopedUia::canAct(step.action, scope);
    return scope;
}

void Session::verifyDesktopInputs(const Step& step, const Element& root) const {
    const auto current = std::ranges::find_if(workflow_.steps, [&step](const Step& prior) { return prior.id == step.id; });
    std::set<std::pair<Control, std::wstring>> checked;
    for (auto position = current; position != workflow_.steps.begin();) {
        const auto& prior = *--position;
        if (prior.action == Action::invoke) return;
        if (!prior.target || (prior.action != Action::setValue && prior.action != Action::selectItem &&
            prior.action != Action::toggle)) continue;
        const auto& selector = prior.target->automationId.empty() ? prior.target->name : prior.target->automationId;
        if (!checked.emplace(prior.target->control, selector).second) continue;
        const auto element = uia_->locate(root, *prior.target);
        if (prior.action == Action::setValue &&
            (ScopedUia::sensitive(element) || ScopedUia::value(element) != prior.value)) {
            throw AutomationError("desktopInputsChanged");
        }
        if (prior.action == Action::selectItem && !ScopedUia::selected(uia_->listItem(element, prior.value))) {
            throw AutomationError("desktopInputsChanged");
        }
        if (prior.action == Action::toggle && ScopedUia::checked(element) != (prior.value == L"on")) {
            throw AutomationError("desktopInputsChanged");
        }
    }
}

void Session::act(const Step& step, const Element& target, bool& dispatched) {
    switch (step.action) {
    case Action::focusWindow:
        if (!visual_) ScopedUia::focus(target, dispatched);
        break;
    case Action::setValue: ScopedUia::setValue(target, step.value, dispatched); break;
    case Action::selectItem: ScopedUia::select(target, dispatched); break;
    case Action::invoke: ScopedUia::invoke(target, dispatched); break;
    case Action::toggle: ScopedUia::setChecked(target, step.value == L"on", dispatched); break;
    case Action::visualClick: throw AutomationError("invalidVisualDispatch");
    case Action::readText:
    case Action::waitFor:
    case Action::verifyArtifact:
        break;
    }
}

const char* Session::expectation(const Step& step, const Element& scope, int baseline, const std::wstring& priorText) {
    switch (step.expect) {
    case Check::windowFocused:
        if (visual_) {
            visual_->requireForeground();
            return nullptr;
        }
        return uia_->focused() ? nullptr : "windowNotFocused";
    case Check::visualChanged:
        return visual_->verifyAfter(*step.visual) ? nullptr : "visualResultNotObserved";
    case Check::valueEquals:
        return ScopedUia::value(uia_->locate(scope, *step.target)) == step.value ? nullptr : "valueMismatch";
    case Check::itemSelected:
        return ScopedUia::selected(uia_->listItem(uia_->locate(scope, *step.target), step.value)) ?
            nullptr : "itemNotSelected";
    case Check::freshResult: {
        const auto result = readResult(observe(scope, *step.observation), baseline);
        if (step.action == Action::invoke && result) {
            queryResult_ = result;
        }
        return result && result == queryResult_ ? nullptr : "freshResultTimeout";
    }
    case Check::exportCompleted:
        if (observe(scope, *step.observation) != L"exported|" + std::to_wstring(queryResult_->revision)) {
            return "exportNotificationTimeout";
        }
        [[fallthrough]];
    case Check::artifactMatches:
        return artifact_->verify(workflow_.reportDate, workflow_.region, queryResult_->count);
    case Check::formSubmitted:
        return observe(scope, *step.observation) == std::to_wstring(baseline + 1) + L"|saved" ?
            nullptr : "submitNotConfirmed";
    case Check::desktopText: {
        const auto current = observe(scope, *step.observation);
        return current != priorText && current.find(step.successText) != std::wstring::npos ?
            nullptr : "successConditionNotObserved";
    }
    case Check::toggleState:
        return ScopedUia::checked(uia_->locate(scope, *step.target)) == (step.value == L"on") ?
            nullptr : "toggleStateMismatch";
    case Check::textRead: {
        const auto target = uia_->locate(scope, *step.target);
        if (ScopedUia::sensitive(target)) throw AutomationError("sensitiveField");
        if (!ScopedUia::visible(target)) return "controlNotVisible";
        auto text = ScopedUia::name(target);
        if (text.empty() || text.find(step.successText) == std::wstring::npos) return "textNotObserved";
        if (text.size() > 2000) throw AutomationError("observedTextTooLarge");
        observedText_ = std::move(text);
        return nullptr;
    }
    }
    throw AutomationError("unsupportedExpectation");
}

void Session::verifyVisualTarget(const VisualClick& click, Clock::time_point deadline) {
    visual_->aim(click);
    const auto settleAt = std::min(deadline, Clock::now() + 100ms);
    while (Clock::now() < settleAt) checkMessage(settleAt);
    visual_->requestFreshFrame();
    const auto frameDeadline = std::min(deadline, Clock::now() + 1s);
    while (true) {
        checkPending();
        try {
            visual_->verifyBefore(click);
            return;
        } catch (const AutomationError& error) {
            if (std::string_view(error.what()) != "visualFrameMissing" || Clock::now() >= frameDeadline) throw;
            checkMessage(std::min(frameDeadline, Clock::now() + 25ms));
        }
    }
}

void Session::execute(const Step& step, Clock::time_point deadline, bool& dispatched,
                      std::wstring_view& phase, std::string_view& code) {
    phase = L"locating";
    while (true) {
        checkPending();
        try {
            prepare(step);
            break;
        } catch (const AutomationError& error) {
            if (!error.retryable || Clock::now() >= deadline) {
                throw;
            }
            checkMessage(std::min(deadline, Clock::now() + 40ms));
        }
    }

    phase = L"awaitingConfirmation";
    const auto token = confirmationToken();
    auto ready = event(L"stepReady");
    json::put(ready, L"stepId", step.id);
    json::put(ready, L"token", token);
    Output::send(ready);
    bool allowed = false;
    while (Clock::now() < deadline && !allowed) {
        allowed = checkMessage(deadline, &step, token);
    }
    if (!allowed) {
        throw AutomationError("confirmationTimeout");
    }

    phase = L"revalidating";
    if (step.visual) verifyVisualTarget(*step.visual, deadline);
    int baseline = 0;
    if (step.action == Action::invoke && (step.expect == Check::freshResult || step.expect == Check::formSubmitted)) {
        baseline = revision(observe(uia_->window(), *step.observation));
        if (baseline < 0) {
            throw AutomationError("resultBaselineUnavailable");
        }
    }
    const auto target = prepare(step);
    const auto priorText = step.expect == Check::desktopText ? observe(uia_->window(), *step.observation) : std::wstring{};
    if (step.expect == Check::desktopText && priorText.find(step.successText) != std::wstring::npos) {
        throw AutomationError("successConditionAlreadyTrue");
    }
    checkPending();
    if (Clock::now() >= deadline) {
        throw AutomationError("dispatchDeadlineExpired");
    }

    const char* failure = "expectationTimeout";
    try {
        phase = L"dispatching";
        if (step.visual) visual_->click(*step.visual, deadline, dispatched);
        else act(step, target, dispatched);
        phase = L"verifying";
        while (Clock::now() < deadline) {
            checkPending();
            try {
                failure = expectation(step, visual_ ? Element{} : uia_->window(), baseline, priorText);
                if (!failure) {
                    if (Clock::now() < deadline) {
                        return;
                    }
                    failure = "expectationTimeout";
                }
            } catch (const AutomationError& error) {
                if (!error.retryable) {
                    throw;
                }
            }
            checkMessage(std::min(deadline, Clock::now() + 40ms));
        }
    } catch (const AutomationError&) {
        if (dispatched && step.verifyArtifactOnFailure &&
            !artifact_->verify(workflow_.reportDate, workflow_.region, queryResult_->count)) {
            code = "artifactRecovered";
            return;
        }
        throw;
    }
    if (dispatched && step.verifyArtifactOnFailure) {
        const auto artifactFailure = artifact_->verify(workflow_.reportDate, workflow_.region, queryResult_->count);
        if (!artifactFailure) {
            code = "artifactRecovered";
            return;
        }
        failure = artifactFailure;
    }
    throw AutomationError(failure);
}

void Session::run() {
    for (const auto& step : workflow_.steps) {
        const auto start = Clock::now();
        bool dispatched = false;
        std::wstring_view phase = L"precondition";
        std::string_view code = "ok";
        try {
            if (workflow_.visual && !visual_) {
                visual_.emplace(processId_, desktopWindow_, *workflow_.application);
            } else if (!workflow_.visual && !uia_) {
                if (artifact_ && !artifact_->absent()) {
                    throw AutomationError("artifactAlreadyExists");
                }
                if (workflow_.application) {
                    uia_.emplace(processId_, desktopWindow_, *workflow_.application);
                } else {
                    uia_.emplace(processId_, workflow_.profile);
                }
            }
            execute(step, start + step.timeout, dispatched, phase, code);
        } catch (const Cancelled&) {
            stepResult(step, dispatched ? L"outcomeUnknown" : L"notSent", phase, start, "cancelled");
            finish(dispatched ? L"needsReview" : L"cancelled");
            return;
        } catch (const AutomationError& error) {
            stepResult(step, dispatched ? L"outcomeUnknown" : L"notSent", phase, start, error.what(), error.matchCount);
            finish(dispatched ? L"needsReview" : L"failed");
            return;
        }
        lastConfirmed_ = step.id;
        stepResult(step, L"confirmed", L"finished", start, code);
    }
    finish(L"succeeded");
}

} // namespace lingxi
