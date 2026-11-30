#pragma once

#include "workflow/json.hpp"
#include "workflow/visual.hpp"

#include <chrono>
#include <optional>
#include <vector>

namespace lingxi {

enum class Action { focusWindow, setValue, selectItem, invoke, waitFor, verifyArtifact, toggle, readText, visualClick };
enum class Check { windowFocused, valueEquals, itemSelected, freshResult, exportCompleted, artifactMatches,
                   formSubmitted, desktopText, toggleState, textRead, visualChanged };
enum class Control { edit, list, button, text, checkbox, listItem };
enum class Profile { report, resume, desktop };
enum class ReportStep : size_t { focus, date, region, query, wait, exportCsv, verify };

struct Locator {
    std::wstring automationId;
    Control control;
    std::wstring name{};
    std::wstring expectedName{};
};

struct DesktopApplication {
    std::wstring image;
    std::wstring className;
};

struct Step {
    std::wstring id;
    Action action{};
    std::optional<Locator> target;
    std::wstring value;
    Check expect{};
    std::optional<Locator> observation;
    std::chrono::milliseconds timeout{};
    bool requiresFreshResult{};
    bool verifyArtifactOnFailure{};
    std::wstring successText{};
    std::optional<VisualClick> visual{};
};

struct Workflow {
    std::wstring versionId;
    std::wstring reportDate;
    std::wstring region;
    std::vector<Step> steps;
    Profile profile{Profile::report};
    std::optional<DesktopApplication> application{};
    bool visual{};

    const Step& step(ReportStep role) const { return steps.at(static_cast<size_t>(role)); }
};

Workflow parseWorkflow(const json::JsonObject& definition, const json::JsonObject& parameters);

} // namespace lingxi
