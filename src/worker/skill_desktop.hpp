#pragma once

#include "worker/channel.hpp"

namespace lingxi {

void skillDesktopAction(const Request& request);
void recordSkillDesktop(InputChannel& input, const Request& request);

} // namespace lingxi
