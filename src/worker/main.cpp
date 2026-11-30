#include "worker/session.hpp"
#include "worker/form_capture.hpp"
#include "worker/desktop_capture.hpp"
#include "worker/desktop_inspect.hpp"
#include "worker/visual_capture.hpp"
#include "worker/skill_desktop.hpp"
#include "workflow/form.hpp"
#include "workflow/desktop.hpp"

#include <fcntl.h>
#include <io.h>

#include <array>
#include <climits>
#include <iostream>
#include <set>
#include <thread>

namespace {

using namespace lingxi;

Workflow validate(const json::JsonObject& body) {
    const auto definition = body.GetNamedObject(L"workflow");
    const auto parameters = body.GetNamedObject(L"parameters");
    const auto profile = json::string(definition, L"window");
    if (profile == L"desktop-window") return parseDesktopWorkflow(definition, parameters);
    if (profile == L"resume-window") return parseResumeWorkflow(definition, parameters);
    return parseWorkflow(definition, parameters);
}

void handle(InputChannel& input, const Request& request, std::set<std::wstring>& usedSessions) {
    try {
        const auto& body = request.body;
        if (request.command == L"skillAction") {
            skillDesktopAction(request);
        } else if (request.command == L"recordSkillDesktop") {
            recordSkillDesktop(input, request);
        } else if (request.command == L"validateWorkflow") {
            json::fields(body, {L"schemaVersion", L"requestId", L"command", L"workflow", L"parameters"});
            const auto workflow = validate(body);
            auto result = Output::event(L"workflowValidated", request.id);
            json::put(result, L"versionId", workflow.versionId);
            Output::send(result);
        } else if (request.command == L"startRun") {
            json::fields(body, {L"schemaVersion", L"requestId", L"command", L"sessionId", L"processId",
                                L"workflow", L"parameters", L"artifactDirectory", L"windowHandle"});
            const auto sessionId = json::identifier(body, L"sessionId");
            if (usedSessions.contains(sessionId)) {
                throw json::Invalid("sessionAlreadyUsed");
            }
            if (usedSessions.size() >= 4096) {
                throw json::Invalid("workerSessionLimit");
            }
            auto workflow = validate(body);
            if (workflow.profile != Profile::report && body.HasKey(L"artifactDirectory")) {
                throw json::Invalid("unexpectedArtifactDirectory");
            }
            if (workflow.profile != Profile::desktop && body.HasKey(L"windowHandle")) {
                throw json::Invalid("unexpectedWindowHandle");
            }
            Session session(input, request, std::move(workflow));
            usedSessions.insert(sessionId);
            session.run();
        } else if (request.command == L"captureForm") {
            captureResumeForm(input, request);
        } else if (request.command == L"captureDesktop") {
            captureDesktop(input, request);
        } else if (request.command == L"captureVisual") {
            captureVisual(input, request);
        } else if (request.command == L"inspectDesktop") {
            inspectDesktop(request);
        } else if (request.command == L"observeDesktop") {
            observeDesktop(request);
        } else if (request.command == L"verifyArtifact") {
            json::fields(body, {L"schemaVersion", L"requestId", L"command", L"sessionId",
                                L"workflow", L"parameters", L"artifactDirectory", L"orderCount"});
            const auto session = json::identifier(body, L"sessionId");
            const auto workflow = parseWorkflow(body.GetNamedObject(L"workflow"), body.GetNamedObject(L"parameters"));
            const auto count = json::integer(body, L"orderCount", 0, INT_MAX);
            const Artifact artifact(json::string(body, L"artifactDirectory", 32000));
            const char* failure = artifact.verify(workflow.reportDate, workflow.region, count);
            auto result = Output::event(L"artifactChecked", request.id);
            json::put(result, L"sessionId", session);
            json::put(result, L"code", winrt::to_hstring(failure ? failure : "ok"));
            Output::send(result);
        } else {
            const bool sessionCommand = request.command == L"continueStep" || request.command == L"cancelRun";
            Output::reject(request.id, sessionCommand ? "noActiveSession" : "unsupportedCommand");
        }
    } catch (const json::Invalid& error) {
        Output::reject(request.id, error.what());
    } catch (const winrt::hresult_error&) {
        Output::reject(request.id, "invalidContract");
    } catch (const std::exception&) {
        Output::reject(request.id, "internalError");
    }
}

void work(InputChannel& input) {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    std::set<std::wstring> usedSessions;
    while (const auto line = input.takeUntil(Clock::time_point::max())) {
        if (const auto request = Request::read(*line)) {
            handle(input, *request, usedSessions);
        }
    }
    winrt::uninit_apartment();
}

} // namespace

int main() {
    if (_setmode(_fileno(stdin), _O_BINARY) == -1 || _setmode(_fileno(stdout), _O_BINARY) == -1) {
        return 2;
    }
    InputChannel input;
    int status = 0;
    std::thread mta([&] {
        try {
            work(input);
        } catch (const winrt::hresult_error&) {
            std::cerr << "Could not initialize the UI Automation apartment.\n";
            status = 3;
        } catch (const std::exception&) {
            std::cerr << "The execution worker stopped unexpectedly.\n";
            status = 4;
        }
    });

    std::array<char, 65538> line{};
    bool accepted = true;
    while (std::cin.getline(line.data(), static_cast<std::streamsize>(line.size()))) {
        if (std::cin.eof()) {
            break;
        }
        const auto length = static_cast<size_t>(std::cin.gcount()) - 1;
        if (length > 65536 || !input.push(std::string(line.data(), length))) {
            accepted = false;
            break;
        }
    }
    const bool truncated = !std::cin.eof() || std::cin.gcount() > 0;
    input.close();
    mta.join();
    if (!accepted || truncated) {
        std::cerr << "Invalid or oversized JSON Lines input.\n";
        return 2;
    }
    return status;
}
