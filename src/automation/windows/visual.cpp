#include "automation/windows/visual.hpp"
#include "automation/windows/window_identity.hpp"

#include <d3d11.h>
#include <dwmapi.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

#include <atomic>
#include <cstring>

namespace lingxi {
namespace {

using namespace winrt::Windows::Graphics;
using namespace winrt::Windows::Graphics::Capture;
using namespace winrt::Windows::Graphics::DirectX;
using namespace winrt::Windows::Graphics::DirectX::Direct3D11;

class PhysicalCoordinates {
public:
    PhysicalCoordinates() : previous_(SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
        if (!previous_) throw AutomationError("visualDpiUnavailable");
    }
    ~PhysicalCoordinates() { SetThreadDpiAwarenessContext(previous_); }
private:
    DPI_AWARENESS_CONTEXT previous_;
};

bool sameSize(const RECT& a, const RECT& b) {
    return a.right - a.left == b.right - b.left && a.bottom - a.top == b.bottom - b.top;
}

RECT frameBounds(HWND window, SizeInt32 size, const RECT& client) {
    const RECT dimensions{0, 0, size.Width, size.Height};
    if (sameSize(dimensions, client)) return client;
    RECT rect{};
    if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &rect, sizeof(rect))) &&
        sameSize(rect, dimensions)) return rect;
    if (GetWindowRect(window, &rect) && sameSize(rect, dimensions)) return rect;
    throw AutomationError("visualFrameGeometryChanged");
}

template <size_t Columns, size_t Rows>
std::array<uint8_t, Columns * Rows * 3> signature(const std::vector<uint8_t>& image, int stride, const RECT& box) {
    std::array<uint8_t, Columns * Rows * 3> result{};
    for (size_t row = 0; row < Rows; ++row) {
        for (size_t col = 0; col < Columns; ++col) {
            std::array<int, 3> totals{};
            for (size_t y = 0; y < 4; ++y) {
                const auto py = box.top + static_cast<long>(((row * 8 + y * 2 + 1) * (box.bottom - box.top)) / (Rows * 8));
                for (size_t x = 0; x < 4; ++x) {
                    const auto px = box.left + static_cast<long>(((col * 8 + x * 2 + 1) * (box.right - box.left)) / (Columns * 8));
                    const auto index = (static_cast<size_t>(py) * stride + px) * 4;
                    for (size_t channel = 0; channel < 3; ++channel) totals[channel] += image[index + channel];
                }
            }
            for (size_t channel = 0; channel < 3; ++channel) {
                result[(row * Columns + col) * 3 + channel] = static_cast<uint8_t>(totals[channel] / 16);
            }
        }
    }
    return result;
}

bool inputIdle() {
    for (const auto key : {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_SHIFT, VK_CONTROL, VK_MENU, VK_LWIN, VK_RWIN}) {
        if ((GetAsyncKeyState(key) & 0x8000) != 0) return false;
    }
    return true;
}

} // namespace

struct ScopedVisual::Capture {
    explicit Capture(HWND window) {
        if (!GraphicsCaptureSession::IsSupported()) throw AutomationError("visualCaptureUnsupported");
        const auto factory = winrt::get_activation_factory<GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        winrt::check_hresult(factory->CreateForWindow(window, winrt::guid_of<GraphicsCaptureItem>(), winrt::put_abi(item)));
        closedSubscription = item.Closed(winrt::auto_revoke, [flag = closed](const auto&, const auto&) { *flag = true; });
        auto createDevice = [&](D3D_DRIVER_TYPE type) {
            return D3D11CreateDevice(nullptr, type, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                D3D11_SDK_VERSION, device.put(), nullptr, context.put());
        };
        if (FAILED(createDevice(D3D_DRIVER_TYPE_HARDWARE))) {
            device = nullptr;
            context = nullptr;
            winrt::check_hresult(createDevice(D3D_DRIVER_TYPE_WARP));
        }
        winrt::com_ptr<::IInspectable> inspectable;
        winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(device.as<IDXGIDevice>().get(), inspectable.put()));
        captureDevice = inspectable.as<IDirect3DDevice>();
        start();
    }

    void start() {
        if (session) session.Close();
        if (pool) pool.Close();
        image.clear();
        previousImage.clear();
        frameTime = 0;
        previousTime = 0;
        startedAt = captureClock();
        pool = Direct3D11CaptureFramePool::CreateFreeThreaded(captureDevice,
            DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, item.Size());
        session = pool.CreateCaptureSession(item);
        session.IsCursorCaptureEnabled(false);
        session.StartCapture();
    }

    bool refresh(HWND window, const RECT& client) {
        Direct3D11CaptureFrame frame{nullptr};
        for (int index = 0; index < 4; ++index) {
            auto next = pool.TryGetNextFrame();
            if (!next) break;
            frame = std::move(next);
        }
        if (!frame) return !image.empty() && sameSize(client, shape);
        const auto timestamp = frame.SystemRelativeTime().count();
        if (timestamp < startedAt || timestamp <= frameTime) return !image.empty() && sameSize(client, shape);
        const auto size = frame.ContentSize();
        const auto full = frameBounds(window, size, client);
        if (client.left < full.left || client.top < full.top || client.right > full.right || client.bottom > full.bottom) {
            throw AutomationError("visualFrameGeometryChanged");
        }
        const auto surface = frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        winrt::com_ptr<ID3D11Texture2D> texture;
        winrt::check_hresult(surface->GetInterface(__uuidof(ID3D11Texture2D), texture.put_void()));
        D3D11_TEXTURE2D_DESC source{};
        texture->GetDesc(&source);
        const D3D11_BOX box{static_cast<UINT>(client.left - full.left), static_cast<UINT>(client.top - full.top), 0,
            static_cast<UINT>(client.right - full.left), static_cast<UINT>(client.bottom - full.top), 1};
        if (box.right > source.Width || box.bottom > source.Height) throw AutomationError("visualFrameGeometryChanged");
        if (!staging || !sameSize(client, shape)) {
            const D3D11_TEXTURE2D_DESC stagingDescription{box.right - box.left, box.bottom - box.top, 1, 1,
                DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
            staging = nullptr;
            winrt::check_hresult(device->CreateTexture2D(&stagingDescription, nullptr, staging.put()));
        }
        const auto width = static_cast<size_t>(client.right - client.left);
        const auto height = static_cast<size_t>(client.bottom - client.top);
        previousImage.swap(image);
        previousShape = shape;
        previousTime = frameTime;
        image.resize(width * height * 4);
        context->CopySubresourceRegion(staging.get(), 0, 0, 0, 0, texture.get(), 0, &box);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        winrt::check_hresult(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped));
        const auto* data = static_cast<const uint8_t*>(mapped.pData);
        for (size_t row = 0; row < height; ++row) {
            std::memcpy(image.data() + row * width * 4, data + row * mapped.RowPitch, width * 4);
        }
        context->Unmap(staging.get(), 0);
        shape = {0, 0, static_cast<long>(width), static_cast<long>(height)};
        frameTime = timestamp;
        return true;
    }

    TargetSignature target(int x, int y, bool previous = false) const {
        const auto& rect = previous ? previousShape : shape;
        const auto radiusX = std::min(rect.right / 2, std::max(32L, rect.right / 14));
        const auto radiusY = std::min(rect.bottom / 2, std::max(24L, rect.bottom / 14));
        const RECT nearby{std::max(0L, x - radiusX), std::max(0L, y - radiusY),
            std::min(rect.right, x + radiusX), std::min(rect.bottom, y + radiusY)};
        return signature<8, 8>(previous ? previousImage : image, rect.right, nearby);
    }

    GraphicsCaptureItem item{nullptr};
    Direct3D11CaptureFramePool pool{nullptr};
    GraphicsCaptureSession session{nullptr};
    IDirect3DDevice captureDevice{nullptr};
    std::shared_ptr<std::atomic_bool> closed = std::make_shared<std::atomic_bool>(false);
    GraphicsCaptureItem::Closed_revoker closedSubscription;
    winrt::com_ptr<ID3D11Device> device;
    winrt::com_ptr<ID3D11DeviceContext> context;
    winrt::com_ptr<ID3D11Texture2D> staging;
    RECT shape{};
    std::vector<uint8_t> image;
    int64_t frameTime{};
    RECT previousShape{};
    std::vector<uint8_t> previousImage;
    int64_t previousTime{};
    int64_t startedAt{};
};

ScopedVisual::ScopedVisual(DWORD processId, HWND window, DesktopApplication application)
    : processId_(processId), window_(window), application_(std::move(application)) {
    bounds();
    try {
        capture_ = std::make_unique<Capture>(window_);
    } catch (const winrt::hresult_error&) {
        throw AutomationError("visualCaptureUnavailable");
    }
}

ScopedVisual::~ScopedVisual() = default;

RECT ScopedVisual::bounds() const {
    if (capture_ && *capture_->closed) throw AutomationError("targetWindowChanged");
    const auto actual = identifyWindow(window_);
    if (!actual || actual->processId != processId_ || actual->className != application_.className ||
        CompareStringOrdinal(actual->image.c_str(), -1, application_.image.c_str(), -1, TRUE) != CSTR_EQUAL) {
        throw AutomationError("targetWindowChanged");
    }
    const auto popup = GetLastActivePopup(window_);
    if (IsIconic(window_) || !IsWindowEnabled(window_) ||
        (popup && popup != window_ && IsWindowVisible(popup))) throw AutomationError("windowNotReady");
    const PhysicalCoordinates physical;
    RECT client{};
    POINT origin{};
    if (!GetClientRect(window_, &client) || !ClientToScreen(window_, &origin)) {
        throw AutomationError("visualFrameGeometryChanged");
    }
    if (client.right < 120 || client.bottom < 90 || client.right > maxVisualDimension || client.bottom > maxVisualDimension ||
        static_cast<int64_t>(client.right) * client.bottom > 24'000'000) throw AutomationError("visualWindowSizeUnsupported");
    OffsetRect(&client, origin.x, origin.y);
    return client;
}

void ScopedVisual::requireForeground() const {
    bounds();
    if (GetForegroundWindow() != window_) throw AutomationError("visualTargetNotForeground", true);
}

bool ScopedVisual::refresh() {
    const PhysicalCoordinates physical;
    const auto client = bounds();
    try {
        return capture_->refresh(window_, client);
    } catch (const winrt::hresult_error&) {
        throw AutomationError("visualCaptureUnavailable");
    }
}

bool ScopedVisual::hit(POINT point) const {
    const PhysicalCoordinates physical;
    if (GetForegroundWindow() != window_) return false;
    const auto top = WindowFromPhysicalPoint(point);
    const auto client = bounds();
    GUITHREADINFO thread{};
    thread.cbSize = sizeof(thread);
    return top && GetAncestor(top, GA_ROOT) == window_ &&
        GetGUIThreadInfo(0, &thread) && (!thread.hwndCapture || thread.hwndCapture == top) &&
        PtInRect(&client, point);
}

std::optional<VisualClick> ScopedVisual::beginClick(const WindowPointerEvent& event) const {
    bounds();
    const bool previous = capture_->frameTime > event.time;
    const auto& rect = previous ? capture_->previousShape : capture_->shape;
    const auto& image = previous ? capture_->previousImage : capture_->image;
    const auto time = previous ? capture_->previousTime : capture_->frameTime;
    if (image.empty() || time == 0 || time > event.time || rect.right != event.client.cx || rect.bottom != event.client.cy ||
        !PtInRect(&rect, event.point)) return std::nullopt;
    const auto x = static_cast<int>(event.point.x);
    const auto y = static_cast<int>(event.point.y);
    return VisualClick{x, y, static_cast<int>(rect.right), static_cast<int>(rect.bottom),
        signature<12, 8>(image, rect.right, rect), {}, capture_->target(x, y, previous)};
}

ScreenSignature ScopedVisual::screen() const {
    if (capture_->image.empty()) throw AutomationError("visualFrameMissing", true);
    return signature<12, 8>(capture_->image, capture_->shape.right, capture_->shape);
}

int64_t ScopedVisual::frameTime() const { return capture_->frameTime; }

RECT ScopedVisual::verifySize(const VisualClick& click) const {
    const auto client = bounds();
    if (client.right - client.left != click.width || client.bottom - client.top != click.height) {
        throw AutomationError("visualWindowResized");
    }
    return client;
}

void ScopedVisual::verifyBefore(const VisualClick& click) {
    requireForeground();
    const auto client = verifySize(click);
    if (!refresh()) throw AutomationError("visualFrameMissing", true);
    const auto current = screen();
    if (!matches(click.before, current) || matches(click.after, current) ||
        !matches(click.anchor, capture_->target(click.x, click.y))) {
        throw AutomationError("visualStartingPageMismatch", true);
    }
    if (!hit({client.left + click.x, client.top + click.y})) throw AutomationError("visualPointObscured", true);
}

bool ScopedVisual::verifyAfter(const VisualClick& click) {
    requireForeground();
    verifySize(click);
    if (!refresh()) throw AutomationError("visualFrameMissing", true);
    if (capture_->frameTime <= dispatchTime_) return false;
    const auto current = screen();
    return matches(click.after, current) && !matches(click.before, current);
}

void ScopedVisual::aim(const VisualClick& click) {
    const PhysicalCoordinates physical;
    verifyBefore(click);
    const auto client = verifySize(click);
    const POINT point{client.left + click.x, client.top + click.y};
    if (!inputIdle() || !hit(point) || !SetCursorPos(point.x, point.y)) throw AutomationError("visualClickUnavailable");
    aimedBounds_ = client;
}

void ScopedVisual::requestFreshFrame() {
    requireForeground();
    try {
        capture_->start();
    } catch (const winrt::hresult_error&) {
        throw AutomationError("visualCaptureUnavailable");
    }
}

void ScopedVisual::click(const VisualClick& click, std::chrono::steady_clock::time_point deadline, bool& dispatched) {
    const PhysicalCoordinates physical;
    const auto client = verifySize(click);
    const POINT point{client.left + click.x, client.top + click.y};
    POINT current{};
    if (!aimedBounds_ || !EqualRect(&client, &*aimedBounds_) || captureClock() - capture_->frameTime > 3'500'000 ||
        !GetCursorPos(&current) || current.x != point.x || current.y != point.y || !inputIdle() || !hit(point)) {
        throw AutomationError("visualClickUnavailable");
    }
    if (std::chrono::steady_clock::now() >= deadline) throw AutomationError("dispatchDeadlineExpired");
    INPUT events[2]{};
    events[0].type = events[1].type = INPUT_MOUSE;
    events[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    events[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    dispatchTime_ = captureClock();
    const auto sent = SendInput(2, events, sizeof(INPUT));
    dispatched = sent != 0;
    if (sent != 2) {
        if (sent == 1 && GetCursorPos(&current) && hit(current)) SendInput(1, &events[1], sizeof(INPUT));
        throw AutomationError("visualClickRejected");
    }
}

} // namespace lingxi
