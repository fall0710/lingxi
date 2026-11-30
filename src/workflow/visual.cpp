#include "workflow/visual.hpp"

#include <cstdlib>

namespace lingxi {
namespace {

constexpr std::wstring_view hex = L"0123456789abcdef";

template <typename Signature>
Signature parseSignature(const json::JsonObject& value, const json::hstring& name) {
    Signature result{};
    const auto text = json::string(value, name, result.size() * 2);
    if (text.size() != result.size() * 2) throw json::Invalid("invalidVisualSignature");
    for (size_t index = 0; index < result.size(); ++index) {
        const auto high = hex.find(text[index * 2]);
        const auto low = hex.find(text[index * 2 + 1]);
        if (high == hex.npos || low == hex.npos) throw json::Invalid("invalidVisualSignature");
        result[index] = static_cast<uint8_t>(high * 16 + low);
    }
    return result;
}

template <typename Signature>
std::wstring encode(const Signature& value) {
    std::wstring result;
    result.reserve(value.size() * 2);
    for (const auto byte : value) {
        result += hex[byte >> 4];
        result += hex[byte & 15];
    }
    return result;
}

template <typename Signature>
bool compare(const Signature& left, const Signature& right, int tolerance, size_t changedAllowance) {
    int difference = 0;
    size_t changedCells = 0;
    for (size_t cell = 0; cell < left.size(); cell += 3) {
        const int blue = std::abs(left[cell] - right[cell]);
        const int green = std::abs(left[cell + 1] - right[cell + 1]);
        const int red = std::abs(left[cell + 2] - right[cell + 2]);
        difference += blue + green + red;
        changedCells += std::max({blue, green, red}) > 36;
    }
    return difference <= tolerance * static_cast<int>(left.size()) && changedCells <= changedAllowance;
}

template <typename Signature>
bool hasContrast(const Signature& value) {
    for (size_t channel = 0; channel < 3; ++channel) {
        auto minimum = value[channel];
        auto maximum = minimum;
        for (size_t index = channel; index < value.size(); index += 3) {
            minimum = std::min(minimum, value[index]);
            maximum = std::max(maximum, value[index]);
        }
        if (maximum - minimum >= 24) return true;
    }
    return false;
}

} // namespace

bool matches(const ScreenSignature& left, const ScreenSignature& right) { return compare(left, right, 12, 13); }
bool matches(const TargetSignature& left, const TargetSignature& right) { return compare(left, right, 15, 12); }

bool hasStructure(const VisualClick& click) {
    return hasContrast(click.before) && hasContrast(click.after) && hasContrast(click.anchor) &&
        !matches(click.before, click.after);
}

VisualClick parseVisualClick(const json::JsonObject& value) {
    json::fields(value, {L"x", L"y", L"width", L"height", L"before", L"after", L"anchor"});
    const auto width = json::integer(value, L"width", 120, maxVisualDimension);
    const auto height = json::integer(value, L"height", 90, maxVisualDimension);
    VisualClick click{json::integer(value, L"x", 0, width - 1), json::integer(value, L"y", 0, height - 1),
        width, height, parseSignature<ScreenSignature>(value, L"before"),
        parseSignature<ScreenSignature>(value, L"after"), parseSignature<TargetSignature>(value, L"anchor")};
    if (!hasStructure(click)) throw json::Invalid("unverifiedVisualTransition");
    return click;
}

json::JsonObject serializeVisualClick(const VisualClick& click) {
    json::JsonObject result;
    json::put(result, L"x", click.x);
    json::put(result, L"y", click.y);
    json::put(result, L"width", click.width);
    json::put(result, L"height", click.height);
    json::put(result, L"before", encode(click.before));
    json::put(result, L"after", encode(click.after));
    json::put(result, L"anchor", encode(click.anchor));
    return result;
}

} // namespace lingxi
