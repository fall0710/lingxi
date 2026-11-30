#include "worker/visual_capture.hpp"

#include "automation/windows/visual.hpp"
#include "workflow/desktop.hpp"

#include <climits>
#include <cstdlib>

namespace lingxi {
namespace {

using namespace std::chrono_literals;

struct Transition {
    VisualClick click;
    int64_t releaseTime;
    Clock::time_point settleAt;
    Clock::time_point deadline;
    std::optional<ScreenSignature> candidate{};
    Clock::time_point stableAt{};
};

json::JsonArray serializeSteps(const std::vector<VisualClick>& clicks) {
    json::JsonArray result;
    for (const auto& click : clicks) {
        json::JsonObject step;
        json::put(step, L"action", L"visualClick");
        step.Insert(L"visual", serializeVisualClick(click));
        result.Append(step);
    }
    return result;
}

bool captureTransition(const ScopedVisual& vision, Transition& transition, std::vector<VisualClick>& result) {
    const auto now = Clock::now();
    if (now < transition.settleAt || vision.frameTime() <= transition.releaseTime) return false;
    transition.click.after = vision.screen();
    if (!hasStructure(transition.click)) {
        transition.candidate.reset();
        return false;
    }
    if (!transition.candidate || !matches(*transition.candidate, transition.click.after)) {
        transition.candidate = transition.click.after;
        transition.stableAt = now + 120ms;
        return false;
    }
    if (now < transition.stableAt) return false;
    result.push_back(std::move(transition.click));
    return true;
}

} // namespace

void captureVisual(InputChannel& input, const Request& request) {
    const auto& body = request.body;
    json::fields(body, {L"schemaVersion", L"requestId", L"command", L"sessionId", L"processId", L"windowHandle", L"application"});
    const auto session = json::identifier(body, L"sessionId");
    const auto handle = parseWindowHandle(body);
    const auto pid = static_cast<DWORD>(json::integer(body, L"processId", 1, INT_MAX));
    const auto application = parseDesktopApplication(body.GetNamedObject(L"application"));
    const auto event = [&](std::wstring_view name) {
        auto message = Output::event(name, request.id);
        json::put(message, L"sessionId", session);
        return message;
    };
    std::vector<VisualClick> recorded;
    const auto finish = [&](std::wstring_view code) {
        auto message = event(L"visualCaptured");
        json::put(message, L"code", code);
        message.Insert(L"steps", serializeSteps(recorded));
        Output::send(message);
    };
    const auto stopRequested = [&](const std::string& line) {
        const auto next = Request::read(line);
        if (!next) return false;
        if (next->command == L"stopCapture" && next->body.GetNamedString(L"sessionId", L"") == session) return true;
        Output::reject(next->id, "busy");
        return false;
    };
    try {
        ScopedVisual vision(pid, handle, application);
        const auto frameDeadline = Clock::now() + 3s;
        while (!vision.refresh()) {
            if (Clock::now() >= frameDeadline) {
                finish(L"visualFrameMissing");
                return;
            }
            if (const auto line = input.takeUntil(Clock::now() + 25ms)) {
                if (stopRequested(*line)) {
                    finish(L"visualNoClicks");
                    return;
                }
            } else if (input.disconnected()) {
                return;
            }
        }
        WindowPointerEvents pointer(handle);
        Output::send(event(L"visualCaptureReady"));
        const auto deadline = Clock::now() + 10min;
        auto sampleAt = Clock::now();
        std::optional<VisualClick> pressed;
        std::optional<Transition> pending;
        bool sawTarget = false;
        bool discarded = false;
        while (Clock::now() < deadline) {
            bool stopping = false;
            if (const auto line = input.takeUntil(Clock::now() + 8ms)) {
                stopping = stopRequested(*line);
            } else if (input.disconnected()) {
                return;
            }
            const auto now = Clock::now();
            const bool active = GetForegroundWindow() == handle;
            sawTarget |= active;
            while (const auto inputEvent = pointer.next()) {
                using Type = WindowPointerEvent::Type;
                sawTarget = true;
                if (inputEvent->type == Type::discarded) {
                    pressed.reset();
                    discarded = true;
                    continue;
                }
                if (inputEvent->type == Type::down) {
                    if (pending) {
                        finish(L"visualUnverifiedClick");
                        return;
                    }
                    pressed = vision.beginClick(*inputEvent);
                    if (!pressed) {
                        finish(L"visualBeforeClickFrameMissing");
                        return;
                    }
                    if (!recorded.empty() && (recorded.back().width != pressed->width ||
                        recorded.back().height != pressed->height || !matches(recorded.back().after, pressed->before))) {
                        finish(L"unverifiedVisualSequence");
                        return;
                    }
                } else if (pressed) {
                    if (pressed->width == inputEvent->client.cx && pressed->height == inputEvent->client.cy &&
                        std::abs(pressed->x - inputEvent->point.x) <= 8 && std::abs(pressed->y - inputEvent->point.y) <= 8) {
                        pending = Transition{*pressed, inputEvent->time, now + 350ms, now + 4s};
                    } else {
                        discarded = true;
                    }
                    pressed.reset();
                }
            }
            if (stopping) {
                if (pending || pressed) {
                    finish(L"visualUnverifiedClick");
                } else {
                    finish(!sawTarget ? L"targetNeverActive" : discarded ? L"visualGestureDiscarded" :
                        recorded.empty() ? L"visualNoClicks" : L"ok");
                }
                return;
            }
            if (pending && !active) {
                finish(L"visualUnverifiedClick");
                return;
            }
            if (active && now >= sampleAt && !pressed) {
                const auto frameReady = vision.refresh();
                if (frameReady && GetForegroundWindow() == handle && pending &&
                    captureTransition(vision, *pending, recorded)) pending.reset();
                sampleAt = now + 45ms;
            }
            if (pending && now >= pending->deadline) {
                finish(L"visualUnverifiedClick");
                return;
            }
            if (recorded.size() >= maxVisualSteps) {
                finish(L"visualStepLimit");
                return;
            }
        }
        finish(L"recordingTimedOut");
    } catch (const AutomationError& error) {
        finish(winrt::to_hstring(error.what()));
    }
}

} // namespace lingxi
