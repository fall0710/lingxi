#include "worker/form_capture.hpp"

#include "automation/windows/uia.hpp"
#include "workflow/form.hpp"

#include <climits>
#include <thread>

namespace lingxi {

void captureResumeForm(InputChannel& input, const Request& request) {
    using namespace std::chrono_literals;
    const auto& body = request.body;
    json::fields(body, {L"schemaVersion", L"requestId", L"command", L"sessionId", L"processId"});
    const auto sessionId = json::identifier(body, L"sessionId");
    const auto processId = static_cast<DWORD>(json::integer(body, L"processId", 1, INT_MAX));
    const auto event = [&](std::wstring_view type) {
        auto result = Output::event(type, request.id);
        json::put(result, L"sessionId", sessionId);
        return result;
    };
    const auto finish = [&](std::string_view code, const std::vector<std::wstring_view>& order) {
        auto result = event(L"formCaptured");
        json::put(result, L"code", winrt::to_hstring(code));
        json::JsonArray steps;
        if (code == "ok") {
            for (const auto key : order) {
                steps.Append(json::JsonValue::CreateStringValue(json::hstring(key)));
            }
            steps.Append(json::JsonValue::CreateStringValue(L"submit"));
        }
        result.Insert(L"steps", steps);
        Output::send(result);
    };
    std::vector<std::wstring_view> order;
    try {
        ScopedUia uia(processId, Profile::resume);
        Element root;
        const auto discoveryDeadline = Clock::now() + 5s;
        while (!root) {
            try {
                root = uia.window();
            } catch (const AutomationError& error) {
                if (!error.retryable || Clock::now() >= discoveryDeadline) {
                    throw;
                }
                std::this_thread::sleep_for(40ms);
            }
        }
        const auto status = [&](const Element& scope) { return ScopedUia::name(uia.locate(scope, resumeStatus)); };
        if (status(root) != L"0|idle") {
            throw AutomationError("freshFormRequired");
        }
        const auto fieldValue = [&](const Element& scope, const FormField& field) {
            return ScopedUia::value(uia.locate(scope, {std::wstring(field.automationId), Control::edit}));
        };
        for (const auto& field : resumeFields) {
            if (!fieldValue(root, field).empty()) {
                throw AutomationError("freshFormRequired");
            }
        }
        Output::send(event(L"formCaptureReady"));
        const auto captureDeadline = Clock::now() + 10min;
        while (Clock::now() < captureDeadline) {
            root = uia.window();
            bool complete = true;
            for (const auto& field : resumeFields) {
                if (fieldValue(root, field).empty()) {
                    complete = false;
                } else if (std::ranges::find(order, field.key) == order.end()) {
                    order.push_back(field.key);
                }
            }
            const auto current = status(root);
            if (current != L"0|idle") {
                finish(complete && current == L"1|saved" ? "ok" : "incompleteDemonstration", order);
                return;
            }
            if (const auto line = input.takeUntil(Clock::now() + 45ms)) {
                if (const auto next = Request::read(*line)) {
                    if (next->command == L"stopCapture" &&
                        next->body.GetNamedString(L"sessionId", L"") == sessionId) {
                        finish("incompleteDemonstration", order);
                        return;
                    }
                    Output::reject(next->id, "busy");
                }
            } else if (input.disconnected()) {
                return;
            }
        }
        finish("recordingTimedOut", order);
    } catch (const AutomationError& error) {
        finish(error.what(), order);
    }
}

} // namespace lingxi
