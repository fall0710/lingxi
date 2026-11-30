#include "worker/artifact.hpp"

#include "automation/windows/handle.hpp"
#include "workflow/json.hpp"

namespace lingxi {

Artifact::Artifact(const std::filesystem::path& directory) : path_(directory / L"report.csv") {
    const DWORD attributes = GetFileAttributesW(directory.c_str());
    if (!directory.is_absolute() || directory != directory.lexically_normal() ||
        attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        throw json::Invalid("invalidArtifactDirectory");
    }
}

bool Artifact::absent() const {
    return GetFileAttributesW(path_.c_str()) == INVALID_FILE_ATTRIBUTES &&
           GetLastError() == ERROR_FILE_NOT_FOUND;
}

const char* Artifact::verify(std::wstring_view date, std::wstring_view region, int count) const {
    const Handle file(CreateFileW(path_.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                  FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!file) {
        return GetLastError() == ERROR_FILE_NOT_FOUND ? "artifactMissing" : "artifactUnreadable";
    }
    BY_HANDLE_FILE_INFORMATION information{};
    if (!GetFileInformationByHandle(file.get(), &information) ||
        information.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT) ||
        information.nNumberOfLinks != 1 || information.nFileSizeHigh || information.nFileSizeLow > 4096) {
        return "invalidArtifactFile";
    }
    std::string content(information.nFileSizeLow, '\0');
    DWORD read = 0;
    if (!ReadFile(file.get(), content.data(), static_cast<DWORD>(content.size()), &read, nullptr) ||
        read != content.size()) {
        return "artifactUnreadable";
    }
    std::string_view csv(content);
    if (csv.starts_with("\xef\xbb\xbf")) {
        csv.remove_prefix(3);
    }
    const auto end = csv.find('\n');
    if (end == std::string_view::npos) {
        return "invalidCsvHeader";
    }
    auto header = csv.substr(0, end);
    if (header.ends_with('\r')) {
        header.remove_suffix(1);
    }
    if (header != "report_date,region,order_count") {
        return "invalidCsvHeader";
    }
    csv.remove_prefix(end + 1);
    if (csv.ends_with('\n')) {
        csv.remove_suffix(1);
        if (csv.ends_with('\r')) {
            csv.remove_suffix(1);
        }
    }
    const auto expected = winrt::to_string(date) + "," + winrt::to_string(region) + "," + std::to_string(count);
    return csv == expected ? nullptr : "invalidCsvRow";
}

} // namespace lingxi
