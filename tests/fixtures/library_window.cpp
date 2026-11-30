#include <Windows.h>

namespace {

constexpr int sectionId = 5101;
constexpr int changesId = 5102;
constexpr int summaryId = 5103;

HWND control(HWND parent, const wchar_t* type, const wchar_t* text, DWORD style,
             int id, int x, int y, int width, int height) {
    return CreateWindowW(type, text, WS_CHILD | WS_VISIBLE | style, x, y, width, height,
        parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
}

void updateSummary(HWND window) {
    const auto section = SendDlgItemMessageW(window, sectionId, LB_GETCURSEL, 0, 0);
    const auto changes = SendDlgItemMessageW(window, changesId, BM_GETCHECK, 0, 0) == BST_CHECKED;
    const wchar_t* summary = section == 1 ?
        (changes ? L"Release notes | Changes only | New offline search" : L"Release notes | All entries | 5 items") :
        (changes ? L"Maintenance | Changes only | No updates" : L"Maintenance | All entries | 2 items");
    wchar_t current[128]{};
    GetDlgItemTextW(window, summaryId, current, 128);
    if (lstrcmpW(current, summary) != 0) SetDlgItemTextW(window, summaryId, summary);
}

LRESULT CALLBACK messages(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_CREATE: {
        const auto sections = control(window, L"LISTBOX", L"", WS_TABSTOP | WS_BORDER | LBS_NOTIFY,
            sectionId, 22, 45, 405, 62);
        if (!sections ||
            !control(window, L"STATIC", L"Library sections", 0, 5104, 22, 22, 405, 23) ||
            !control(window, L"BUTTON", L"Show changes only", WS_TABSTOP | BS_AUTOCHECKBOX, changesId, 22, 124, 250, 28) ||
            !control(window, L"STATIC", L"", 0, summaryId, 22, 179, 405, 38)) return -1;
        SendMessageW(sections, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Maintenance"));
        SendMessageW(sections, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Release notes"));
        SendMessageW(sections, LB_SETCURSEL, 0, 0);
        updateSummary(window);
        // The Win32 UIA proxy can set list selection without emitting LBN_SELCHANGE.
        if (!SetTimer(window, 1, 35, nullptr)) return -1;
        return 0;
    }
    case WM_COMMAND:
    case WM_TIMER:
        updateSummary(window);
        return 0;
    case WM_DESTROY:
        KillTimer(window, 1);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    WNDCLASSW klass{};
    klass.lpfnWndProc = messages;
    klass.hInstance = instance;
    klass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    klass.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    klass.lpszClassName = L"Lingxi.LibraryFixture.v1";
    if (!RegisterClassW(&klass)) return 1;
    const auto window = CreateWindowW(klass.lpszClassName, L"Knowledge Library Fixture", WS_OVERLAPPEDWINDOW,
        160, 130, 470, 275, nullptr, nullptr, instance, nullptr);
    if (!window) return 2;
    ShowWindow(window, show);
    UpdateWindow(window);
    MSG message{};
    BOOL status{};
    while ((status = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        if (!IsDialogMessageW(window, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    return status == 0 ? 0 : 3;
}
