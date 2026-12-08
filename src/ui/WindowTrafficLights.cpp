#include "pch.h"

#include "core/MathUtil.h"
#include "ui/WindowTrafficLights.h"

WindowTrafficLights* WindowTrafficLights::s_instance = nullptr;

namespace {

constexpr wchar_t kLeftTrafficClass[] = L"MacDockTrafficLeftOverlay";
constexpr wchar_t kRightMaskClass[] = L"MacDockTrafficRightMask";
constexpr UINT kTrafficSyncMsg = WM_APP + 61;

std::mutex g_styleMutex;
std::unordered_map<HWND, LONG_PTR> g_emergencyStyles;

void RecordModifiedStyle(HWND hwnd, LONG_PTR origStyle) {
    std::lock_guard<std::mutex> lock(g_styleMutex);
    g_emergencyStyles.emplace(hwnd, origStyle);
}

void ClearEmergencyStyles() {
    std::lock_guard<std::mutex> lock(g_styleMutex);
    g_emergencyStyles.clear();
}

}  // namespace

WindowTrafficLights::~WindowTrafficLights() {
    Shutdown();
    if (s_instance == this) s_instance = nullptr;
}

void WindowTrafficLights::EmergencyRestoreAllStyles() {
    std::unordered_map<HWND, LONG_PTR> copy;
    {
        std::lock_guard<std::mutex> lock(g_styleMutex);
        copy.swap(g_emergencyStyles);
    }
    for (const auto& [h, orig] : copy) {
        if (h && IsWindow(h)) {
            SetWindowLongPtrW(h, GWL_STYLE, orig);
            SetWindowPos(h, nullptr, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        }
    }
}

void WindowTrafficLights::Initialize(HINSTANCE hInst, MinimizeCallback onMinimize) {
    m_hInst = hInst;
    m_onMinimize = std::move(onMinimize);
    s_instance = this;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_HAND);
    wc.lpfnWndProc = &WindowTrafficLights::LeftWndProc;
    wc.lpszClassName = kLeftTrafficClass;
    RegisterClassExW(&wc);

    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = &WindowTrafficLights::RightMaskWndProc;
    wc.lpszClassName = kRightMaskClass;
    RegisterClassExW(&wc);

    m_leftHwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, kLeftTrafficClass,
        L"MacDockTrafficLeft", WS_POPUP, 0, 0, 76, 26, nullptr, nullptr, hInst, this);

    m_rightMaskHwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, kRightMaskClass,
        L"MacDockTrafficMask", WS_POPUP, 0, 0, 138, 30, nullptr, nullptr, hInst, this);
}

void WindowTrafficLights::Shutdown() {
    SetEnabled(false);
    m_d2dFactory = nullptr;
    m_wicFactory = nullptr;
    if (m_leftHwnd) {
        DestroyWindow(m_leftHwnd);
        m_leftHwnd = nullptr;
    }
    if (m_rightMaskHwnd) {
        DestroyWindow(m_rightMaskHwnd);
        m_rightMaskHwnd = nullptr;
    }
}

void WindowTrafficLights::SetEnabled(bool enabled) {
    if (m_enabled == enabled) return;
    m_enabled = enabled;

    if (!m_enabled) {
        if (m_hookFg) {
            UnhookWinEvent(m_hookFg);
            m_hookFg = nullptr;
        }
        if (m_hookDestroy) {
            UnhookWinEvent(m_hookDestroy);
            m_hookDestroy = nullptr;
        }
        if (m_hookLoc) {
            UnhookWinEvent(m_hookLoc);
            m_hookLoc = nullptr;
        }
        HideOverlays();
        RestoreAllModifiedStyles();
        return;
    }

    m_hookFg = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_MINIMIZEEND, nullptr,
                               &WindowTrafficLights::WinEventProc, 0, 0,
                               WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    // 仅订阅 DESTROY 与 LOCATIONCHANGE，避免监听 DESTROY..LOCATIONCHANGE 中间的 SHOW/FOCUS/STATECHANGE 风暴
    m_hookDestroy = SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_DESTROY, nullptr,
                                    &WindowTrafficLights::WinEventProc, 0, 0,
                                    WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    m_hookLoc = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, nullptr,
                                &WindowTrafficLights::WinEventProc, 0, 0,
                                WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    RefreshForeground();
}

void WindowTrafficLights::RestoreAllModifiedStyles() {
    for (const auto& [h, orig] : m_savedStyles) {
        if (h && IsWindow(h)) {
            SetWindowLongPtrW(h, GWL_STYLE, orig);
            SetWindowPos(h, nullptr, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        }
    }
    m_savedStyles.clear();
    ClearEmergencyStyles();
}

void CALLBACK WindowTrafficLights::WinEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject,
                                                LONG idChild, DWORD, DWORD) {
    if (!s_instance || !s_instance->m_enabled || !s_instance->m_leftHwnd) return;
    if (idObject != OBJID_WINDOW || idChild != CHILDID_SELF) return;

    if (event == EVENT_SYSTEM_FOREGROUND || event == EVENT_SYSTEM_MOVESIZEEND ||
        event == EVENT_SYSTEM_MINIMIZESTART || event == EVENT_SYSTEM_MINIMIZEEND) {
        PostMessageW(s_instance->m_leftHwnd, kTrafficSyncMsg, 1, 0);
    } else if (event == EVENT_OBJECT_LOCATIONCHANGE || event == EVENT_OBJECT_DESTROY) {
        if (hwnd == s_instance->m_targetHwnd) {
            PostMessageW(s_instance->m_leftHwnd, kTrafficSyncMsg, 0, 0);
        }
    }
}

bool WindowTrafficLights::IsEligibleAppWindow(HWND hwnd) const {
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsIconic(hwnd)) return false;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == GetCurrentProcessId()) return false;  // MacDock 自身窗口已内置原生红黄绿按钮

    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((style & WS_CHILD) != 0) return false;
    if ((exStyle & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) != 0) return false;
    if (GetWindow(hwnd, GW_OWNER) != nullptr) return false;

    wchar_t cls[64]{};
    GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
    if (wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0 ||
        wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
        wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0 || wcscmp(cls, L"#32770") == 0) {
        return false;
    }

    RECT wr{};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &wr, sizeof(wr)))) {
        GetWindowRect(hwnd, &wr);
    }
    const int w = wr.right - wr.left;
    const int h = wr.bottom - wr.top;
    if (w < 360 || h < 200) return false;

    // 排除无边框独占全屏游戏/全屏视频窗口
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(mon, &mi)) {
        if (wr.left <= mi.rcMonitor.left && wr.top <= mi.rcMonitor.top &&
            wr.right >= mi.rcMonitor.right && wr.bottom >= mi.rcMonitor.bottom && !IsZoomed(hwnd)) {
            return false;
        }
    }
    return true;
}

void WindowTrafficLights::RefreshForeground() {
    if (!m_enabled) return;
    HWND fg = GetForegroundWindow();
    if (fg == m_leftHwnd || fg == m_rightMaskHwnd) return;
    if (!IsEligibleAppWindow(fg)) {
        HideOverlays();
        return;
    }
    AttachToWindow(fg);
}

void WindowTrafficLights::AttachToWindow(HWND target) {
    m_targetHwnd = target;
    UINT dpi = GetDpiForWindow(target);
    if (dpi == 0) dpi = 96;
    m_dpiScale = static_cast<float>(dpi) / 96.0f;

    // 检测是否为传统标准标题栏窗口：直接移除 WS_SYSMENU 让 DWM 原生取消右侧 - □ ×
    wchar_t cls[64]{};
    GetClassNameW(target, cls, ARRAYSIZE(cls));
    const bool isCustomClientBar =
        (wcsstr(cls, L"Chrome_WidgetWin") != nullptr) ||
        (wcscmp(cls, L"ApplicationFrameWindow") == 0) ||
        (wcscmp(cls, L"WinUIDesktopWin32WindowClass") == 0) ||
        (wcscmp(cls, L"CASCADIA_HOSTING_WINDOW_CLASS") == 0);

    const LONG_PTR curStyle = GetWindowLongPtrW(target, GWL_STYLE);
    if (!isCustomClientBar && (curStyle & WS_CAPTION) == WS_CAPTION && (curStyle & WS_SYSMENU) != 0) {
        if (m_savedStyles.find(target) == m_savedStyles.end()) {
            m_savedStyles[target] = curStyle;
            RecordModifiedStyle(target, curStyle);
            SetWindowLongPtrW(target, GWL_STYLE, curStyle & ~WS_SYSMENU);
            SetWindowPos(target, nullptr, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        }
        m_needsRightMask = false;
    } else {
        // Electron / VS Code / Antigravity / UWP 等自绘标题栏：使用同色无缝遮罩隐藏右侧原生 - □ ×
        m_needsRightMask = true;
    }

    UpdateOverlayPositions(true);
}

void WindowTrafficLights::HideOverlays() {
    m_targetHwnd = nullptr;
    m_hoverGroup = false;
    m_hoverBtn = -1;
    if (m_leftHwnd) ShowWindow(m_leftHwnd, SW_HIDE);
    if (m_rightMaskHwnd) ShowWindow(m_rightMaskHwnd, SW_HIDE);
}

void WindowTrafficLights::UpdateOverlayPositions(bool resampleColor) {
    if (!m_enabled || !m_targetHwnd || !IsEligibleAppWindow(m_targetHwnd)) {
        HideOverlays();
        return;
    }

    RECT wr{};
    if (FAILED(DwmGetWindowAttribute(m_targetHwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &wr, sizeof(wr)))) {
        GetWindowRect(m_targetHwnd, &wr);
    }

    // 仅在切换前台窗口/首次附着时采样标题栏底色，避免窗口拖动期间每帧触发 GetPixel 桌面 GPU 回读
    if (resampleColor) {
        if (HDC hdc = GetDC(nullptr)) {
            const int sampleX = std::max(static_cast<int>(wr.left + 90),
                                         static_cast<int>(wr.right - std::lround(154.0f * m_dpiScale)));
            const int sampleY = wr.top + static_cast<int>(std::lround(14.0f * m_dpiScale));
            const COLORREF px = GetPixel(hdc, sampleX, sampleY);
            if (px != CLR_INVALID) m_sampledTitleBg = px;
            ReleaseDC(nullptr, hdc);
        }
    }

    const int leftW = static_cast<int>(std::lround(72.0f * m_dpiScale));
    const int leftH = static_cast<int>(std::lround(24.0f * m_dpiScale));
    const int leftX = wr.left + static_cast<int>(std::lround(10.0f * m_dpiScale));
    const int leftY = wr.top + static_cast<int>(std::lround(5.0f * m_dpiScale));

    RenderLeftLayered();
    SetWindowPos(m_leftHwnd, HWND_TOPMOST, leftX, leftY, leftW, leftH, SWP_NOACTIVATE | SWP_SHOWWINDOW);

    if (m_needsRightMask && m_rightMaskHwnd) {
        const int maskW = static_cast<int>(std::lround(134.0f * m_dpiScale));
        const int maskH = static_cast<int>(std::lround(28.0f * m_dpiScale));
        const int maskX = wr.right - maskW - static_cast<int>(std::lround(4.0f * m_dpiScale));
        const int maskY = wr.top + static_cast<int>(std::lround(2.0f * m_dpiScale));
        RenderRightMaskLayered();
        SetWindowPos(m_rightMaskHwnd, HWND_TOPMOST, maskX, maskY, maskW, maskH,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
    } else if (m_rightMaskHwnd) {
        ShowWindow(m_rightMaskHwnd, SW_HIDE);
    }
}

void WindowTrafficLights::RenderLeftLayered() {
    if (!m_leftHwnd) return;
    if (m_leftRendered && m_lastLeftDpi == m_dpiScale && m_lastLeftColor == m_sampledTitleBg &&
        m_lastLeftHoverGroup == m_hoverGroup && m_lastLeftHoverBtn == m_hoverBtn) {
        return;
    }

    const int w = std::max(48, static_cast<int>(std::lround(72.0f * m_dpiScale)));
    const int h = std::max(18, static_cast<int>(std::lround(24.0f * m_dpiScale)));
    const float s = m_dpiScale;

    if (!m_wicFactory) {
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(m_wicFactory.put())))) {
            return;
        }
    }
    winrt::com_ptr<IWICBitmap> wicBmp;
    if (FAILED(m_wicFactory->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand,
                                          wicBmp.put()))) {
        return;
    }
    if (!m_d2dFactory) {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(m_d2dFactory.put())))) {
            return;
        }
    }

    const auto rtProps = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
    winrt::com_ptr<ID2D1RenderTarget> rt;
    if (FAILED(m_d2dFactory->CreateWicBitmapRenderTarget(wicBmp.get(), rtProps, rt.put()))) return;

    rt->BeginDraw();
    rt->Clear(D2D1::ColorF(0, 0, 0, 0));
    rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    // 融合当前窗口标题栏底色的圆润底衬（自然覆盖原窗口左上角文字/小图标）
    const float bgR = GetRValue(m_sampledTitleBg) / 255.0f;
    const float bgG = GetGValue(m_sampledTitleBg) / 255.0f;
    const float bgB = GetBValue(m_sampledTitleBg) / 255.0f;
    winrt::com_ptr<ID2D1SolidColorBrush> pillB, redB, yelB, grnB, symB;
    rt->CreateSolidColorBrush(D2D1::ColorF(bgR, bgG, bgB, 0.98f), pillB.put());
    rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 95 / 255.0f, 86 / 255.0f, 1.0f), redB.put());
    rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 189 / 255.0f, 46 / 255.0f, 1.0f), yelB.put());
    rt->CreateSolidColorBrush(D2D1::ColorF(39 / 255.0f, 201 / 255.0f, 63 / 255.0f, 1.0f), grnB.put());
    rt->CreateSolidColorBrush(D2D1::ColorF(0.18f, 0.08f, 0.06f, 0.86f), symB.put());

    rt->FillRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h)),
                          h * 0.45f, h * 0.45f),
        pillB.get());

    const float cy = h * 0.5f;
    const float rad = 6.2f * s;
    const float cx[3] = {14.0f * s, 35.0f * s, 56.0f * s};
    ID2D1SolidColorBrush* brushes[3] = {redB.get(), yelB.get(), grnB.get()};

    for (int i = 0; i < 3; ++i) {
        const float r = (m_hoverBtn == i) ? rad * 1.08f : rad;
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx[i], cy), r, r), brushes[i]);
    }

    if (m_hoverGroup) {
        const float sw = std::max(1.2f, 1.35f * s);
        // 红：×
        const float d = 2.6f * s;
        rt->DrawLine(D2D1::Point2F(cx[0] - d, cy - d), D2D1::Point2F(cx[0] + d, cy + d), symB.get(), sw);
        rt->DrawLine(D2D1::Point2F(cx[0] + d, cy - d), D2D1::Point2F(cx[0] - d, cy + d), symB.get(), sw);
        // 黄：−
        rt->DrawLine(D2D1::Point2F(cx[1] - 3.2f * s, cy), D2D1::Point2F(cx[1] + 3.2f * s, cy), symB.get(), sw);
        // 绿：+ / 全屏缩放符号
        rt->DrawLine(D2D1::Point2F(cx[2] - 2.8f * s, cy), D2D1::Point2F(cx[2] + 2.8f * s, cy), symB.get(), sw);
        rt->DrawLine(D2D1::Point2F(cx[2], cy - 2.8f * s), D2D1::Point2F(cx[2], cy + 2.8f * s), symB.get(), sw);
    }

    rt->EndDraw();

    HDC hdcScr = GetDC(nullptr);
    HDC hdcMem = CreateCompatibleDC(hdcScr);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP hbm = CreateDIBSection(hdcScr, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (hbm && bits) {
        wicBmp->CopyPixels(nullptr, w * 4, w * h * 4, static_cast<BYTE*>(bits));
        HGDIOBJ old = SelectObject(hdcMem, hbm);
        SIZE sz{w, h};
        POINT ptSrc{0, 0};
        BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        UpdateLayeredWindow(m_leftHwnd, hdcScr, nullptr, &sz, hdcMem, &ptSrc, 0, &bf, ULW_ALPHA);
        SelectObject(hdcMem, old);
        DeleteObject(hbm);
        m_leftRendered = true;
        m_lastLeftDpi = m_dpiScale;
        m_lastLeftColor = m_sampledTitleBg;
        m_lastLeftHoverGroup = m_hoverGroup;
        m_lastLeftHoverBtn = m_hoverBtn;
    }
    DeleteDC(hdcMem);
    ReleaseDC(nullptr, hdcScr);
}

void WindowTrafficLights::RenderRightMaskLayered() {
    if (!m_rightMaskHwnd) return;
    if (m_rightRendered && m_lastRightDpi == m_dpiScale && m_lastRightColor == m_sampledTitleBg) {
        return;
    }
    const int w = std::max(80, static_cast<int>(std::lround(134.0f * m_dpiScale)));
    const int h = std::max(20, static_cast<int>(std::lround(28.0f * m_dpiScale)));

    HDC hdcScr = GetDC(nullptr);
    HDC hdcMem = CreateCompatibleDC(hdcScr);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP hbm = CreateDIBSection(hdcScr, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (hbm && bits) {
        const uint8_t r = GetRValue(m_sampledTitleBg);
        const uint8_t g = GetGValue(m_sampledTitleBg);
        const uint8_t b = GetBValue(m_sampledTitleBg);
        auto* px = static_cast<uint8_t*>(bits);
        for (int i = 0; i < w * h; ++i) {
            px[i * 4 + 0] = b;
            px[i * 4 + 1] = g;
            px[i * 4 + 2] = r;
            px[i * 4 + 3] = 255;
        }
        HGDIOBJ old = SelectObject(hdcMem, hbm);
        SIZE sz{w, h};
        POINT ptSrc{0, 0};
        BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        UpdateLayeredWindow(m_rightMaskHwnd, hdcScr, nullptr, &sz, hdcMem, &ptSrc, 0, &bf, ULW_ALPHA);
        SelectObject(hdcMem, old);
        DeleteObject(hbm);
        m_rightRendered = true;
        m_lastRightDpi = m_dpiScale;
        m_lastRightColor = m_sampledTitleBg;
    }
    DeleteDC(hdcMem);
    ReleaseDC(nullptr, hdcScr);
}

LRESULT CALLBACK WindowTrafficLights::LeftWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    WindowTrafficLights* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<WindowTrafficLights*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<WindowTrafficLights*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleLeftMessage(hwnd, msg, wParam, lParam)
                : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK WindowTrafficLights::RightMaskWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    WindowTrafficLights* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<WindowTrafficLights*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<WindowTrafficLights*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleRightMaskMessage(hwnd, msg, wParam, lParam)
                : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT WindowTrafficLights::HandleRightMaskMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (msg == WM_LBUTTONDOWN && m_targetHwnd && IsWindow(m_targetHwnd)) {
        // 在右上角遮罩区按下允许直接拖动下方目标窗口标题栏
        ReleaseCapture();
        SendMessageW(m_targetHwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
        return 0;
    }
    if (msg == WM_LBUTTONDBLCLK && m_targetHwnd && IsWindow(m_targetHwnd)) {
        ShowWindowAsync(m_targetHwnd, IsZoomed(m_targetHwnd) ? SW_RESTORE : SW_MAXIMIZE);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT WindowTrafficLights::HandleLeftMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == kTrafficSyncMsg) {
        if (wParam == 1) RefreshForeground();
        else UpdateOverlayPositions(false);
        return 0;
    }

    switch (msg) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_MOUSEMOVE: {
            bool entered = false;
            if (!m_hoverGroup) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                m_hoverGroup = true;
                entered = true;
            }
            const float dipX = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale;
            int btn = -1;
            if (dipX >= 4.0f && dipX <= 24.0f) btn = 0;
            else if (dipX >= 25.0f && dipX <= 45.0f) btn = 1;
            else if (dipX >= 46.0f && dipX <= 68.0f) btn = 2;
            if (btn != m_hoverBtn || entered) {
                m_hoverBtn = btn;
                RenderLeftLayered();
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            m_hoverGroup = false;
            m_hoverBtn = -1;
            RenderLeftLayered();
            return 0;

        case WM_LBUTTONUP: {
            const float dipX = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale;
            HWND target = m_targetHwnd;
            if (!target || !IsWindow(target)) return 0;

            if (dipX >= 4.0f && dipX <= 24.0f) {
                HideOverlays();
                PostMessageW(target, WM_CLOSE, 0, 0);
            } else if (dipX >= 25.0f && dipX <= 45.0f) {
                HideOverlays();
                if (m_onMinimize) m_onMinimize(target);
                else ShowWindowAsync(target, SW_MINIMIZE);
            } else if (dipX >= 46.0f && dipX <= 68.0f) {
                ShowWindowAsync(target, IsZoomed(target) ? SW_RESTORE : SW_MAXIMIZE);
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
