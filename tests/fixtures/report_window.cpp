#include "automation/windows/handle.hpp"

#include <Shellapi.h>

#include <array>
#include <filesystem>
#include <string>
#include <string_view>

namespace {

constexpr int dateId = 1001;
constexpr int regionId = 1002;
constexpr int queryId = 1003;
constexpr int resultId = 1004;
constexpr int exportId = 1005;
constexpr int exportStatusId = 1006;
constexpr int outputDirectoryId = 1007;
constexpr wchar_t windowClass[] = L"Lingxi.ReportFixture.v1";
constexpr std::array<const wchar_t*, 2> regions{L"华东", L"华南"};

struct Report {
    std::wstring date;
    std::wstring region;
    int orderCount{};
};

std::string utf8(const std::wstring& text) {
    const int sourceSize = static_cast<int>(text.size());
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), sourceSize,
                                         nullptr, 0, nullptr, nullptr);
    std::string result(size, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), sourceSize,
                        result.data(), size, nullptr, nullptr);
    return result;
}

bool writeCsv(const std::filesystem::path& directory, const std::string& csv) {
    const auto staging = directory / L"report.csv.part";
    const auto destination = directory / L"report.csv";
    {
        const lingxi::Handle file(CreateFileW(staging.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                              FILE_ATTRIBUTE_NORMAL, nullptr));
        DWORD written = 0;
        if (!file || !WriteFile(file.get(), csv.data(), static_cast<DWORD>(csv.size()), &written, nullptr) ||
            written != csv.size() || !FlushFileBuffers(file.get())) {
            return false;
        }
    }
    return MoveFileExW(staging.c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH);
}

class ReportWindow {
public:
    ReportWindow(std::filesystem::path output, std::wstring scenario)
        : directory_(std::move(output)), scenario_(std::move(scenario)) {}

    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
        if (message == WM_NCCREATE) {
            auto& fixture = *static_cast<ReportWindow*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
            fixture.window_ = window;
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&fixture));
        }
        const auto fixture = reinterpret_cast<ReportWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (fixture) {
            return fixture->handle(message, wParam, lParam);
        }
        return DefWindowProcW(window, message, wParam, lParam);
    }

private:
    HWND control(const wchar_t* type, const wchar_t* text, DWORD style,
                 int x, int y, int width, int height, int id = 0) const {
        auto child = CreateWindowExW(0, type, text, WS_CHILD | WS_VISIBLE | style, x, y, width, height, window_,
                                     reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
        if (child) {
            SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
        }
        return child;
    }

    bool createControls() {
        control(L"STATIC", L"Report date (YYYY-MM-DD)", 0, 20, 20, 250, 20);
        date_ = control(L"EDIT", L"", WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, 20, 42, 180, 24, dateId);
        control(L"STATIC", L"Region", 0, 20, 84, 140, 20);
        region_ = control(L"LISTBOX", L"", WS_BORDER | WS_TABSTOP | LBS_NOTIFY, 20, 105, 180, 58, regionId);
        queryButton_ = control(L"BUTTON", L"Query", WS_TABSTOP, 20, 180, 100, 30, queryId);
        exportButton_ = control(L"BUTTON", L"Export CSV", WS_TABSTOP, 140, 180, 100, 30, exportId);
        result_ = control(L"STATIC", L"0|idle", 0, 20, 232, 400, 24, resultId);
        exportStatus_ = control(L"STATIC", L"pending", 0, 20, 262, 400, 24, exportStatusId);
        const auto output = control(L"STATIC", directory_.c_str(), SS_LEFTNOWORDWRAP | SS_NOPREFIX,
                                    20, 289, 400, 24, outputDirectoryId);
        if (!date_ || !region_ || !queryButton_ || !exportButton_ || !result_ || !exportStatus_ || !output) {
            return false;
        }
        SendMessageW(date_, EM_SETLIMITTEXT, 10, 0);
        for (const auto* name : regions) {
            if (SendMessageW(region_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name)) < 0) {
                return false;
            }
        }
        if (scenario_ == L"ambiguous-query" &&
            !control(L"BUTTON", L"Query", WS_TABSTOP, 260, 180, 100, 30, queryId)) {
            return false;
        }
        if (scenario_ == L"stale-query") {
            showResult({L"2026-11-24", L"华东", 12});
        }
        return true;
    }

    Report filterSnapshot() const {
        wchar_t date[32]{};
        GetWindowTextW(date_, date, static_cast<int>(std::size(date)));
        const auto index = SendMessageW(region_, LB_GETCURSEL, 0, 0);
        const std::wstring region = index >= 0 && index < static_cast<LRESULT>(regions.size()) ?
                                   regions[static_cast<size_t>(index)] : L"";
        int count = 0;
        if (std::wstring_view(date) == L"2026-11-24" && region == L"华东") {
            count = 12;
        } else if (std::wstring_view(date) == L"2026-11-25" && region == L"华南") {
            count = 7;
        }
        return {date, region, count};
    }

    void showResult(Report report) {
        queried_ = std::move(report);
        revision_ = queryInvocations_;
        const auto text = std::to_wstring(revision_) + L"|" + queried_.date + L"|" + queried_.region +
                          L"|" + std::to_wstring(queried_.orderCount);
        SetWindowTextW(result_, text.c_str());
    }

    void exportReport() const {
        if (revision_ == 0 || scenario_ == L"no-export") {
            return;
        }
        const std::string csv = scenario_ == L"bad-export" ?
            "date,region,count\r\nwrong,wrong,0\r\n" :
            "report_date,region,order_count\r\n" + utf8(queried_.date) + "," + utf8(queried_.region) +
                "," + std::to_string(queried_.orderCount) + "\r\n";
        if (writeCsv(directory_, csv) && scenario_ != L"silent-export") {
            const auto status = L"exported|" + std::to_wstring(revision_);
            SetWindowTextW(exportStatus_, status.c_str());
        }
    }

    LRESULT handle(UINT message, WPARAM wParam, LPARAM lParam) {
        switch (message) {
        case WM_CREATE:
            return createControls() ? 0 : -1;
        case WM_COMMAND:
            if (HIWORD(wParam) == BN_CLICKED && reinterpret_cast<HWND>(lParam) == queryButton_) {
                ++queryInvocations_;
                if (scenario_ == L"slow-pointer") Sleep(130);
                if (scenario_ == L"owned-dialog") {
                    MessageBoxW(window_, L"Synthetic selected-window dialog", L"Lingxi Fixture Dialog", MB_OK);
                }
                if (scenario_ != L"stale-query") {
                    pending_ = filterSnapshot();
                    SetTimer(window_, 1, 90, nullptr);
                }
                return 0;
            }
            if (HIWORD(wParam) == BN_CLICKED && reinterpret_cast<HWND>(lParam) == exportButton_) {
                exportReport();
                return 0;
            }
            break;
        case WM_TIMER:
            if (wParam == 1) {
                KillTimer(window_, 1);
                showResult(std::move(pending_));
                return 0;
            }
            break;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(window_, message, wParam, lParam);
    }

    const std::filesystem::path directory_;
    const std::wstring scenario_;
    HWND window_{};
    HWND date_{};
    HWND region_{};
    HWND queryButton_{};
    HWND exportButton_{};
    HWND result_{};
    HWND exportStatus_{};
    Report pending_{};
    Report queried_{};
    int revision_{};
    int queryInvocations_ = scenario_ == L"stale-query" ? 1 : 0;
};

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    int argc = 0;
    auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv || argc != 3) {
        LocalFree(argv);
        return 2;
    }
    const std::filesystem::path directory(argv[1]);
    const std::wstring scenario(argv[2]);
    LocalFree(argv);
    if (!directory.is_absolute() || !std::filesystem::is_directory(directory)) {
        return 2;
    }
    ReportWindow fixture(directory, scenario);
    WNDCLASSW type{};
    type.lpfnWndProc = &ReportWindow::procedure;
    type.hInstance = instance;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    type.lpszClassName = windowClass;
    if (!RegisterClassW(&type)) {
        return 3;
    }
    const auto window = CreateWindowExW(0, windowClass, L"Lingxi Report Fixture", WS_OVERLAPPEDWINDOW,
                                         CW_USEDEFAULT, CW_USEDEFAULT, 480, 386,
                                         nullptr, nullptr, instance, &fixture);
    if (!window) {
        return 4;
    }
    ShowWindow(window, show);
    UpdateWindow(window);
    MSG message{};
    BOOL result;
    while ((result = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return result == 0 ? 0 : 5;
}
