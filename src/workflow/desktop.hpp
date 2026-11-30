#pragma once

#include "workflow/workflow.hpp"

namespace lingxi {

Workflow parseDesktopWorkflow(const json::JsonObject& definition, const json::JsonObject& parameters);
DesktopApplication parseDesktopApplication(const json::JsonObject& value);
json::JsonObject serializeLocator(const Locator& locator);

} // namespace lingxi
