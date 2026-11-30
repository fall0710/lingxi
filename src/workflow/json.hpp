#pragma once

#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>

#include <algorithm>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <string_view>

namespace lingxi::json {

using namespace winrt::Windows::Data::Json;
using winrt::hstring;

struct Invalid : std::runtime_error {
    using std::runtime_error::runtime_error;
};

inline void fields(const JsonObject& object, std::initializer_list<std::wstring_view> allowed) {
    for (const auto& entry : object) {
        const auto storage = entry.Key();
        const std::wstring_view key{storage};
        if (std::find(allowed.begin(), allowed.end(), key) == allowed.end()) {
            throw Invalid("unexpectedField");
        }
    }
}

inline std::wstring string(const JsonObject& object, const hstring& key, size_t limit = 160) {
    const auto value = object.GetNamedString(key);
    if (value.empty() || value.size() > limit || std::wstring_view(value).find(L'\0') != std::wstring_view::npos) {
        throw Invalid("invalidString");
    }
    return std::wstring(value);
}

inline int integer(const JsonObject& object, const hstring& key, int minimum, int maximum) {
    const auto value = object.GetNamedNumber(key);
    if (!(value >= minimum && value <= maximum) || value != static_cast<int>(value)) {
        throw Invalid("invalidInteger");
    }
    return static_cast<int>(value);
}

inline std::wstring identifier(const JsonObject& object, const hstring& key) {
    const auto value = string(object, key, 80);
    if (value.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") !=
        std::wstring::npos) {
        throw Invalid("invalidIdentifier");
    }
    return value;
}

inline void put(JsonObject& object, const hstring& key, std::wstring_view value) {
    object.Insert(key, JsonValue::CreateStringValue(hstring(value)));
}

inline void put(JsonObject& object, const hstring& key, double value) {
    object.Insert(key, JsonValue::CreateNumberValue(value));
}

} // namespace lingxi::json
