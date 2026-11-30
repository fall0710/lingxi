#pragma once

#include <filesystem>
#include <string_view>

namespace lingxi {

class Artifact {
public:
    explicit Artifact(const std::filesystem::path& directory);
    std::filesystem::path directory() const { return path_.parent_path(); }
    bool absent() const;
    const char* verify(std::wstring_view date, std::wstring_view region, int count) const;

private:
    const std::filesystem::path path_;
};

} // namespace lingxi
