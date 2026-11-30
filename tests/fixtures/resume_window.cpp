#include <Windows.h>
#include <Shellapi.h>

#include "automation/windows/handle.hpp"
#include "workflow/json.hpp"

#include <array>
#include <filesystem>
#include <string>

namespace {

constexpr std::array<int, 3> editIds{2101, 2102, 2103};
constexpr std::array<const wchar_t*, 3> labels{L"姓名", L"电子邮箱", L"联系电话"};
constexpr int submitId = 2104;
constexpr int statusId = 2105;

bool saveRecord(const std::filesystem::path& destination, const std::array<std::wstring, 3>& values) {
    lingxi::json::JsonObject record;
    lingxi::json::put(record, L"name", values[0]);
    lingxi::json::put(record, L"email", values[1]);
    lingxi::json::put(record, L"phone", values[2]);
    const auto bytes = winrt::to_string(record.Stringify()) + '\n';
    auto pending = destination;
    pending += L".part";
    {
        const lingxi::Handle file(CreateFileW(pending.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL, nullptr));
        DWORD written = 0;
        if (!file || !WriteFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) ||
            written != bytes.size() || !FlushFileBuffers(file.get())) {
            return false;
        }
    }
    return MoveFileExW(pending.c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH);
}

class Window {
public:
    std::filesystem::path output;

    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
        if (message == WM_NCCREATE) {
            const auto state = static_cast<Window*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
            state->window_ = window;
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        }
        const auto state = reinterpret_cast<Window*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        return state ? state->message(message, wParam, lParam) : DefWindowProcW(window, message, wParam, lParam);
    }

private:
    HWND add(const wchar_t* type, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id = 0) {
        const auto control = CreateWindowExW(0, type, text, WS_CHILD | WS_VISIBLE | style,
            x, y, w, h, window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
        return control;
    }

    void submit() {
        std::array<std::wstring, 3> values;
        for (size_t index = 0; index < edits_.size(); ++index) {
            wchar_t text[130]{};
            GetWindowTextW(edits_[index], text, static_cast<int>(std::size(text)));
            values[index] = text;
            if (values[index].empty()) {
                SetWindowTextW(status_, L"请填写所有字段");
                return;
            }
        }
        try {
            if (!saveRecord(output, values)) {
                SetWindowTextW(status_, L"保存失败");
                return;
            }
        } catch (const winrt::hresult_error&) {
            SetWindowTextW(status_, L"保存失败");
            return;
        }
        const auto count = std::to_wstring(++saved_);
        const auto result = L"已保存候选人，当前记录数 " + count;
        SetWindowTextW(visibleStatus_, result.c_str());
        SetWindowTextW(status_, (count + L"|saved").c_str());
        EnableWindow(submit_, FALSE);
    }

    LRESULT message(UINT message, WPARAM wParam, LPARAM lParam) {
        switch (message) {
        case WM_CREATE:
            for (size_t index = 0; index < edits_.size(); ++index) {
                const int y = 18 + static_cast<int>(index) * 52;
                add(L"STATIC", labels[index], 0, 18, y, 300, 18);
                edits_[index] = add(L"EDIT", L"", WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL,
                    18, y + 19, 345, 25, editIds[index]);
                if (!edits_[index]) {
                    return -1;
                }
                SendMessageW(edits_[index], EM_SETLIMITTEXT, 120, 0);
            }
            submit_ = add(L"BUTTON", L"保存候选人", WS_TABSTOP, 18, 186, 120, 31, submitId);
            visibleStatus_ = add(L"STATIC", L"请填写候选人信息", 0, 18, 230, 345, 22);
            status_ = add(L"STATIC", L"0|idle", 0, 18, 255, 345, 19, statusId);
            return submit_ && visibleStatus_ && status_ ? 0 : -1;
        case WM_COMMAND:
            if (HIWORD(wParam) == BN_CLICKED && reinterpret_cast<HWND>(lParam) == submit_) {
                if (IsWindowEnabled(submit_)) {
                    submit();
                }
                return 0;
            }
            break;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(window_, message, wParam, lParam);
    }

    HWND window_{};
    std::array<HWND, 3> edits_{};
    HWND submit_{};
    HWND status_{};
    HWND visibleStatus_{};
    int saved_{};
};

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    Window state;
    int argc{};
    const auto arguments = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (arguments && argc == 3 && std::wstring_view(arguments[1]) == L"--record") {
        state.output = arguments[2];
    }
    LocalFree(arguments);
    if (!state.output.is_absolute() || state.output.extension() != L".json") {
        return 4;
    }
    WNDCLASSW klass{};
    klass.lpfnWndProc = &Window::procedure;
    klass.hInstance = instance;
    klass.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    klass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    klass.lpszClassName = L"Lingxi.ResumeFixture.v1";
    if (!RegisterClassW(&klass)) {
        return 1;
    }
    const auto window = CreateWindowExW(WS_EX_CONTROLPARENT, klass.lpszClassName, L"Lingxi Resume Fixture", WS_OVERLAPPEDWINDOW,
        100, 100, 407, 335, nullptr, nullptr, instance, &state);
    if (!window) {
        return 2;
    }
    ShowWindow(window, show);
    UpdateWindow(window);
    MSG message{};
    BOOL result;
    while ((result = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        if (!IsDialogMessageW(window, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    return result == 0 ? 0 : 3;
}
