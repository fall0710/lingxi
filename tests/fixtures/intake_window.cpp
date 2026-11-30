#include <Windows.h>

#include <array>

namespace {

struct Input {
    int id;
    const wchar_t* label;
    DWORD style;
    const wchar_t* initial;
};

constexpr std::array inputs{
    Input{4301, L"Supplier reference", ES_AUTOHSCROLL, L""},
    Input{4302, L"Received quantity (whole number)", ES_NUMBER, L""},
    Input{4303, L"Delivery location", ES_AUTOHSCROLL, L""},
    Input{4304, L"Verification password", ES_PASSWORD, L"synthetic-protected-value"},
};

LRESULT CALLBACK messages(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_CREATE) {
        int y = 18;
        for (const auto& input : inputs) {
            if (!CreateWindowW(L"STATIC", input.label, WS_CHILD | WS_VISIBLE, 18, y, 300, 19,
                    window, nullptr, nullptr, nullptr) ||
                !CreateWindowW(L"EDIT", input.initial, WS_CHILD | WS_VISIBLE | WS_BORDER | WS_TABSTOP | input.style,
                    18, y + 22, 325, 26, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(input.id)), nullptr, nullptr)) {
                return -1;
            }
            y += 58;
        }
        return 0;
    }
    if (message == WM_DESTROY) {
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
    klass.lpszClassName = L"Lingxi.IntakeFixture.v1";
    if (!RegisterClassW(&klass)) return 1;
    const auto window = CreateWindowW(klass.lpszClassName, L"Warehouse Intake Fixture", WS_OVERLAPPEDWINDOW,
        100, 100, 390, 315, nullptr, nullptr, instance, nullptr);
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
