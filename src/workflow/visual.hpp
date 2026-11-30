#pragma once

#include "workflow/json.hpp"

#include <array>
#include <cstdint>

namespace lingxi {

using ScreenSignature = std::array<uint8_t, 12 * 8 * 3>;
using TargetSignature = std::array<uint8_t, 8 * 8 * 3>;

struct VisualClick {
    int x{};
    int y{};
    int width{};
    int height{};
    ScreenSignature before{};
    ScreenSignature after{};
    TargetSignature anchor{};
};

inline constexpr size_t maxVisualSteps = 24;
inline constexpr int maxVisualDimension = 7680;

bool matches(const ScreenSignature& left, const ScreenSignature& right);
bool matches(const TargetSignature& left, const TargetSignature& right);
bool hasStructure(const VisualClick& click);
VisualClick parseVisualClick(const json::JsonObject& value);
json::JsonObject serializeVisualClick(const VisualClick& click);

} // namespace lingxi
