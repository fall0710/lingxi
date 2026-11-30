#include <Windows.h>
#include <windowsx.h>

#include <array>
#include <cwchar>
#include <string_view>

namespace {

constexpr auto windowClass = L"Lingxi.CanvasFixture.v1";
constexpr LONG_PTR pageMask = 3;
constexpr LONG_PTR hoverEnabled = 4;
constexpr LONG_PTR hoverVisible = 8;
constexpr std::array titles{L"Canvas Fixture | Overview", L"Canvas Fixture | Workbench", L"Canvas Fixture | Archive"};
constexpr std::array headings{L"Overview", L"Workbench", L"Archive"};
constexpr std::array backgrounds{RGB(22, 48, 86), RGB(23, 84, 65), RGB(95, 45, 38)};
constexpr std::array panelColors{RGB(207, 227, 242), RGB(211, 231, 186), RGB(241, 190, 163)};
constexpr std::array accentColors{RGB(75, 151, 220), RGB(142, 187, 74), RGB(238, 146, 61)};

void fill(HDC dc, const RECT& rect, COLORREF color) {
    const auto brush = CreateSolidBrush(color);
    FillRect(dc, &rect, brush);
    DeleteObject(brush);
}

RECT button(HWND window) {
    RECT rect{};
    GetClientRect(window, &rect);
    const auto x = rect.right / 2;
    const auto y = rect.bottom * 2 / 3;
    return {x - 112, y - 42, x + 112, y + 42};
}

void paint(HWND window, size_t page, bool showHover) {
    PAINTSTRUCT ps{};
    const auto dc = BeginPaint(window, &ps);
    RECT rect{};
    GetClientRect(window, &rect);
    fill(dc, rect, backgrounds[page]);
    fill(dc, {32, 32, rect.right - 32, rect.bottom * 4 / 9}, panelColors[page]);
    fill(dc, {32, rect.bottom - 45, rect.right - 32, rect.bottom - 25}, accentColors[page]);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, backgrounds[page]);
    const std::wstring_view title = headings[page];
    TextOutW(dc, 55, 60, title.data(), static_cast<int>(title.size()));
    auto card = button(window);
    fill(dc, card, panelColors[page]);
    const auto middle = (card.left + card.right) / 2;
    fill(dc, {middle, card.top, card.right, card.bottom}, accentColors[page]);
    constexpr std::wstring_view label = L"Open next view";
    TextOutW(dc, card.left + 24, card.top + 32, label.data(), static_cast<int>(label.size()));
    if (showHover) {
        fill(dc, {14, 18, rect.right - 14, rect.bottom - 18}, RGB(245, 215, 118));
        fill(dc, {30, 145, rect.right - 30, rect.bottom - 34}, RGB(117, 34, 56));
        constexpr std::wstring_view overlay = L"Pointer preview";
        TextOutW(dc, 55, 60, overlay.data(), static_cast<int>(overlay.size()));
    }
    EndPaint(window, &ps);
}

LRESULT CALLBACK messages(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    const auto state = GetWindowLongPtrW(window, GWLP_USERDATA);
    const auto page = static_cast<size_t>(state & pageMask);
    switch (message) {
    case WM_CREATE: {
        const auto settings = reinterpret_cast<CREATESTRUCTW*>(lParam);
        const auto first = static_cast<size_t>(reinterpret_cast<UINT_PTR>(settings->lpCreateParams));
        SetWindowLongPtrW(window, GWLP_USERDATA, static_cast<LONG_PTR>(first));
        SetWindowTextW(window, titles[first & pageMask]);
        return 0;
    }
    case WM_PAINT:
        paint(window, page, (state & hoverVisible) != 0);
        return 0;
    case WM_MOUSEMOVE:
        if (state & hoverEnabled) {
            const auto card = button(window);
            const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            const auto next = PtInRect(&card, point) ? state | hoverVisible : state & ~hoverVisible;
            if (next != state) {
                SetWindowLongPtrW(window, GWLP_USERDATA, next);
                InvalidateRect(window, nullptr, TRUE);
            }
        }
        return 0;
    case WM_LBUTTONUP: {
        const auto card = button(window);
        const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        if (page + 1 < titles.size() && PtInRect(&card, point)) {
            SetWindowLongPtrW(window, GWLP_USERDATA, (state & ~pageMask) | static_cast<LONG_PTR>(page + 1));
            SetWindowTextW(window, titles[page + 1]);
            if (const auto parent = GetParent(window)) {
                DWORD_PTR result{};
                SendMessageTimeoutW(parent, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(titles[page + 1]),
                    SMTO_ABORTIFHUNG, 1000, &result);
            }
            InvalidateRect(window, nullptr, TRUE);
        }
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR arguments, int show) {
    WNDCLASSW klass{};
    klass.lpfnWndProc = messages;
    klass.hInstance = instance;
    klass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    klass.lpszClassName = windowClass;
    if (!RegisterClassW(&klass)) return 1;
    const std::wstring_view options(arguments);
    if (options.starts_with(L"render-in=")) {
        const auto root = reinterpret_cast<HWND>(std::wcstoull(arguments + 10, nullptr, 10));
        wchar_t parentClass[64]{};
        RECT client{};
        if (!GetClassNameW(root, parentClass, static_cast<int>(std::size(parentClass))) ||
            std::wstring_view(parentClass) != windowClass || !GetClientRect(root, &client)) return 4;
        const auto child = CreateWindowW(windowClass, titles[0], WS_CHILD | WS_VISIBLE,
            0, 0, client.right, client.bottom, root, nullptr, instance, nullptr);
        if (!child) return 5;
        UpdateWindow(child);
        MSG message{};
        BOOL status{};
        while ((status = GetMessageW(&message, nullptr, 0, 0)) > 0) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        return status == 0 ? 0 : 3;
    }
    const UINT_PTR page = options.find(L"wrong-page") != std::wstring_view::npos ? 2 : 0;
    const UINT_PTR flags = options.find(L"hover-panel") != std::wstring_view::npos ? hoverEnabled : 0;
    const auto window = CreateWindowW(windowClass, titles[page], WS_OVERLAPPEDWINDOW, 160, 130, 640, 435,
        nullptr, nullptr, instance, reinterpret_cast<void*>(page | flags));
    if (!window) return 2;
    ShowWindow(window, show);
    UpdateWindow(window);
    MSG message{};
    BOOL status{};
    while ((status = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return status == 0 ? 0 : 3;
}
