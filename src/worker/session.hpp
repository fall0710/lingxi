#pragma once

#include "automation/windows/uia.hpp"
#include "automation/windows/visual.hpp"
#include "worker/artifact.hpp"
#include "worker/channel.hpp"

namespace lingxi {

class Session {
public:
    Session(InputChannel& input, const Request& request, Workflow workflow);
    void run();

private:
    struct Result {
        int revision{};
        int count{};
        bool operator==(const Result&) const = default;
    };

    json::JsonObject event(std::wstring_view type) const;
    void finish(std::wstring_view status) const;
    void stepResult(const Step& step, std::wstring_view dispatch, std::wstring_view phase,
                    Clock::time_point start, std::string_view code, int matches = -1) const;
    void execute(const Step& step, Clock::time_point deadline, bool& dispatched,
                 std::wstring_view& phase, std::string_view& code);
    Element prepare(const Step& step);
    void verifyVisualTarget(const VisualClick& click, Clock::time_point deadline);
    void verifyDesktopInputs(const Step& step, const Element& root) const;
    void act(const Step& step, const Element& target, bool& dispatched);
    const char* expectation(const Step& step, const Element& scope, int baseline, const std::wstring& priorText);
    bool checkMessage(Clock::time_point deadline, const Step* step = nullptr, std::wstring_view token = {});
    void checkPending();
    std::wstring observe(const Element& scope, const Locator& locator) const;
    std::optional<Result> readResult(const std::wstring& text, int baseline) const;

    InputChannel& input_;
    const std::wstring requestId_;
    const std::wstring sessionId_;
    const Workflow workflow_;
    const DWORD processId_;
    HWND desktopWindow_{};
    std::optional<Artifact> artifact_;
    std::optional<ScopedUia> uia_;
    std::optional<ScopedVisual> visual_;
    std::optional<Result> queryResult_;
    std::wstring lastConfirmed_;
    std::wstring observedText_;
};

} // namespace lingxi
