#include "pch.h"

#include "core/MathUtil.h"
#include "dock/DockTrayPopupWindow.h"
#include "render/CompositionHost.h"
#include "render/GraphicsDevice.h"
#include "render/LiquidGlass.h"
#include "shell/Launcher.h"

#ifndef DWMWA_USE_HOSTBACKDROPBRUSH
#define DWMWA_USE_HOSTBACKDROPBRUSH 17
#endif

namespace {

constexpr wchar_t kTrayPopupClass[] = L"MacDockTrayPopup";
constexpr float kPanelW = 368.0f;
constexpr float kPanelH = 446.0f;
constexpr float kShadowPad = 14.0f;
constexpr float kListTop = 48.0f;
constexpr float kListBottom = 248.0f;
constexpr float kRowH = 34.0f;
constexpr float kRowGap = 7.0f;
constexpr UINT_PTR kTimerTrayAnim = 612;
constexpr UINT_PTR kTimerDeactivateGuard = 613;

void DrawPinVectorGlyph(ID2D1DeviceContext* ctx, float cx, float cy, float s, bool pinned,
                        ID2D1Brush* brush) {
    // 简洁矢量图钉图标：固定态为实心竖直图钉，未固定态为轻斜线框图钉
    const float headR = 3.6f * s;
    const float headY = cy - 2.6f * s;
    if (pinned) {
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, headY), headR, headR), brush);
        ctx->DrawLine(D2D1::Point2F(cx - 4.2f * s, cy + 0.8f * s),
                      D2D1::Point2F(cx + 4.2f * s, cy + 0.8f * s), brush, 1.5f * s);
        ctx->DrawLine(D2D1::Point2F(cx, cy + 0.8f * s), D2D1::Point2F(cx, cy + 5.8f * s), brush, 1.5f * s);
    } else {
        ctx->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, headY), headR * 0.9f, headR * 0.9f), brush,
                         1.25f * s);
        ctx->DrawLine(D2D1::Point2F(cx - 3.6f * s, cy + 0.9f * s),
                      D2D1::Point2F(cx + 3.6f * s, cy + 0.9f * s), brush, 1.25f * s);
        ctx->DrawLine(D2D1::Point2F(cx, cy + 0.9f * s), D2D1::Point2F(cx, cy + 5.4f * s), brush, 1.25f * s);
    }
}

}  // namespace

DockTrayPopupWindow::~DockTrayPopupWindow() {
    if (m_hwnd) {
        KillTimer(m_hwnd, kTimerTrayAnim);
        DestroyWindow(m_hwnd);
    }
}

void DockTrayPopupWindow::Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx,
                                     Callbacks callbacks) {
    m_callbacks = std::move(callbacks);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = &DockTrayPopupWindow::WndProc;
    wc.lpszClassName = kTrayPopupClass;
    RegisterClassExW(&wc);

    m_hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kTrayPopupClass,
                             L"MacDockTrayPopup", WS_POPUP, 0, 0, 396, 474, nullptr, nullptr, hInst, this);
    if (!m_hwnd) return;

    const BOOL enableBackdrop = TRUE;
    DwmSetWindowAttribute(m_hwnd, DWMWA_USE_HOSTBACKDROPBRUSH, &enableBackdrop, sizeof(enableBackdrop));
    m_glass.Attach(m_hwnd, host, gfx, true);

    m_rcCollapse = {kPanelW - 122.0f, 14.0f, 56.0f, 24.0f};
    m_rcRefresh = {kPanelW - 60.0f, 14.0f, 46.0f, 24.0f};
    m_rcListViewport = {14.0f, kListTop, kPanelW - 28.0f, kListBottom - kListTop};
    m_rcFooter = {14.0f, kPanelH - 46.0f, kPanelW - 28.0f, 32.0f};

    static const wchar_t* kTileNames[] = {L"Wi-Fi 网络", L"蓝牙设备", L"液态控制中心",
                                          L"通知中心",  L"活动监视器", L"系统设置"};
    m_tiles.clear();
    const float gap = 8.0f;
    const float tileW = (kPanelW - 28.0f - gap * 2.0f) / 3.0f;
    const float tileH = 42.0f;
    const float startY = 286.0f;
    for (int i = 0; i < 6; ++i) {
        const int r = i / 3;
        const int c = i % 3;
        m_tiles.push_back({i + 1, kTileNames[i],
                           {14.0f + c * (tileW + gap), startY + r * (tileH + gap), tileW, tileH}});
    }
}

float DockTrayPopupWindow::MaxListScrollDip() const {
    const size_t rows = (m_bgApps.size() + 1) / 2;
    const float contentH = rows > 0 ? (static_cast<float>(rows) * (kRowH + kRowGap) - kRowGap) : 0.0f;
    return std::max(0.0f, contentH - m_rcListViewport.h + 4.0f);
}

void DockTrayPopupWindow::RebuildVisibleTrayRects() {
    m_trayHits.clear();
    const float maxSc = MaxListScrollDip();
    m_scrollDip = mathx::Clamp(m_scrollDip, 0.0f, maxSc);

    const float gap = 7.0f;
    const float scrollReserve = (maxSc > 1.0f) ? 8.0f : 0.0f;
    const float colW = (m_rcListViewport.w - gap - scrollReserve) * 0.5f;

    for (size_t i = 0; i < m_bgApps.size(); ++i) {
        const int r = static_cast<int>(i) / 2;
        const int c = static_cast<int>(i) % 2;
        const float rx = m_rcListViewport.x + c * (colW + gap);
        const float ry = m_rcListViewport.y + r * (kRowH + kRowGap) - m_scrollDip;
        if (ry + kRowH < m_rcListViewport.y - 2.0f || ry > m_rcListViewport.y + m_rcListViewport.h + 2.0f) {
            continue;
        }
        const RectF cardRc{rx, ry, colW, kRowH};
        const RectF pinRc{rx + colW - 25.0f, ry + 4.0f, 22.0f, kRowH - 8.0f};
        m_trayHits.push_back({i, cardRc, pinRc});
    }
}

void DockTrayPopupWindow::RefreshIcons() {
    m_bgApps = TrayBridge::EnumerateBackgroundApps(64);

    // 已固定到菜单栏的后台应用排在前面，方便随时管理
    std::stable_sort(m_bgApps.begin(), m_bgApps.end(),
                     [this](const BackgroundTrayApp& a, const BackgroundTrayApp& b) {
                         const bool pa = m_callbacks.isTrayAppPinned && m_callbacks.isTrayAppPinned(a.pinKey);
                         const bool pb = m_callbacks.isTrayAppPinned && m_callbacks.isTrayAppPinned(b.pinKey);
                         if (pa != pb) return pa;
                         return a.name < b.name;
                     });
    RebuildVisibleTrayRects();
}

void DockTrayPopupWindow::Toggle(int anchorScreenX, int anchorScreenY, bool dropFromTop, const Theme& theme,
                                 float dpiScale) {
    if (m_visible) {
        Hide();
        return;
    }
    if (!m_hwnd) return;

    m_theme = theme;
    m_dpiScale = std::max(1.0f, dpiScale);
    m_scrollDip = 0.0f;
    m_hoverTray = -1;
    m_hoverPin = false;
    m_hoverTile = -1;
    m_hoverFooter = false;
    m_hoverRefresh = false;
    m_hoverCollapse = false;
    m_suppressDeactivateHide = false;
    m_leftButtonWasDown = false;
    KillTimer(m_hwnd, kTimerDeactivateGuard);

    RefreshIcons();

    // iOS 26 液态玻璃：高饱和通透背景折射，降低深灰浊度
    m_glass.ConfigureCard(kPanelW, kPanelH, kShadowPad, 22.0f, m_dpiScale, m_theme, 30.0f,
                          m_theme.dark ? 0.36f : 0.48f);
    m_titleFmt = m_glass.CreateTextFormat(13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_itemFmt = m_glass.CreateTextFormat(11.4f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_centerFmt = m_glass.CreateTextFormat(11.4f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_CENTER, true);
    m_smallFmt = m_glass.CreateTextFormat(10.6f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_CENTER, true);

    HMONITOR mon = MonitorFromPoint(POINT{anchorScreenX, anchorScreenY}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);

    const int winW = m_glass.WindowWidthPx();
    const int winH = m_glass.WindowHeightPx();
    const int padPx = static_cast<int>(m_glass.ShadowPadPx());
    int left = anchorScreenX - winW / 2;
    int top = 0;

    if (dropFromTop) {
        // 顶部菜单栏点击：精确贴靠在对应按钮正下方，向下弹性展开！
        m_popFromTop = true;
        top = anchorScreenY + static_cast<int>(4.0f * m_dpiScale) - padPx;
    } else {
        // 底部 Dock 点击：锚定在对应按钮正上方，向上弹性展开！
        m_popFromTop = false;
        top = anchorScreenY - winH + padPx - static_cast<int>(10.0f * m_dpiScale);
        if (top < mi.rcMonitor.top + 32 - padPx) {
            top = anchorScreenY + static_cast<int>(8.0f * m_dpiScale) - padPx;
            m_popFromTop = true;
        }
    }

    m_targetLeftPx = std::clamp(left, static_cast<int>(mi.rcMonitor.left) + 8 - padPx,
                                static_cast<int>(mi.rcMonitor.right) - winW + padPx - 8);
    m_targetTopPx = std::clamp(top, static_cast<int>(mi.rcMonitor.top) + 28 - padPx,
                               static_cast<int>(mi.rcMonitor.bottom) - winH + padPx - 8);

    m_animProgress.Snap(0.0f);
    m_animProgress.target = 1.0f;

    Redraw();
    const int slidePx = static_cast<int>(std::lround((m_popFromTop ? -16.0f : 16.0f) * m_dpiScale));
    SetWindowPos(m_hwnd, HWND_TOPMOST, m_targetLeftPx, m_targetTopPx + slidePx, winW, winH, SWP_SHOWWINDOW);
    SetForegroundWindow(m_hwnd);
    SetTimer(m_hwnd, kTimerTrayAnim, 16, nullptr);
    m_visible = true;
}

void DockTrayPopupWindow::StepPopAnim() {
    if (!m_visible || !m_hwnd) return;
    const SpringParams sp = SpringParams::FromResponse(0.18f, 0.86f);
    const bool moving = m_animProgress.Step(0.016f, sp, 0.005f);
    const float rem = 1.0f - m_animProgress.value;
    const int slidePx = static_cast<int>(std::lround((m_popFromTop ? -16.0f : 16.0f) * rem * m_dpiScale));
    SetWindowPos(m_hwnd, HWND_TOPMOST, m_targetLeftPx, m_targetTopPx + slidePx, 0, 0,
                 SWP_NOSIZE | SWP_NOACTIVATE);
    m_glass.Root().Opacity(mathx::Clamp(m_animProgress.value, 0.0f, 1.0f));
    if (!moving) {
        m_glass.Root().Opacity(1.0f);
        KillTimer(m_hwnd, kTimerTrayAnim);
    }
}

void DockTrayPopupWindow::Hide() {
    if (!m_visible) return;
    m_visible = false;
    m_suppressDeactivateHide = false;
    m_leftButtonWasDown = false;
    KillTimer(m_hwnd, kTimerTrayAnim);
    KillTimer(m_hwnd, kTimerDeactivateGuard);
    ShowWindow(m_hwnd, SW_HIDE);
    m_glass.ReleaseSurfaces();
}

void DockTrayPopupWindow::Redraw() {
    const float s = m_dpiScale;
    const float wPx = m_glass.CardWidthPx();
    const float hPx = m_glass.CardHeightPx();
    const float rPx = std::round(22.0f * s);
    const bool tbHidden = m_callbacks.isNativeTaskbarHidden && m_callbacks.isNativeTaskbarHidden();
    const bool collapsed = m_callbacks.isTrayCollapsed && m_callbacks.isTrayCollapsed();
    const D2D1_COLOR_F accentCol = D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.96f);

    m_glass.DrawForeground([&](ID2D1DeviceContext* ctx) {
        ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

        // iOS 26 液态玻璃外壳（曲面高光 + 对角菲涅耳折射边，彻底告别生硬黑线框！）
        LiquidGlass::DrawGlassShell(ctx, D2D1::RectF(0.0f, 0.0f, wPx, hPx), rPx, m_theme.dark, s);

        winrt::com_ptr<ID2D1SolidColorBrush> textB, subB, accentB, whiteB, dotB, scrollB;
        ctx->CreateSolidColorBrush(m_theme.tooltipText.ToD2D(), textB.put());
        D2D1_COLOR_F sc = m_theme.tooltipText.ToD2D();
        sc.a *= 0.64f;
        ctx->CreateSolidColorBrush(sc, subB.put());
        ctx->CreateSolidColorBrush(accentCol, accentB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.98f), whiteB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(48 / 255.0f, 209 / 255.0f, 88 / 255.0f, 0.95f), dotB.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.34f) : D2D1::ColorF(0, 0, 0, 0.24f), scrollB.put());

        if (m_titleFmt) {
            const std::wstring hdr =
                L"全部后台应用 (" + std::to_wstring(m_bgApps.size()) + L")";
            ctx->DrawTextW(hdr.c_str(), static_cast<UINT32>(hdr.size()), m_titleFmt.get(),
                           D2D1::RectF(16.0f * s, 14.0f * s, (kPanelW - 130.0f) * s, 38.0f * s), textB.get());
        }

        // 顶栏收缩/展开按钮
        {
            const D2D1_RECT_F cr = D2D1::RectF(m_rcCollapse.x * s, m_rcCollapse.y * s,
                                               (m_rcCollapse.x + m_rcCollapse.w) * s,
                                               (m_rcCollapse.y + m_rcCollapse.h) * s);
            LiquidGlass::DrawGlassPill(ctx, cr, 9.0f * s, m_hoverCollapse, collapsed, accentCol,
                                       m_theme.dark, s);
            if (m_smallFmt) {
                const wchar_t* lbl = collapsed ? L"展开顶栏" : L"收缩顶栏";
                ctx->DrawTextW(lbl, static_cast<UINT32>(wcslen(lbl)), m_smallFmt.get(), cr,
                               collapsed ? whiteB.get() : textB.get());
            }
        }

        // 刷新按钮
        {
            const D2D1_RECT_F rr = D2D1::RectF(m_rcRefresh.x * s, m_rcRefresh.y * s,
                                               (m_rcRefresh.x + m_rcRefresh.w) * s,
                                               (m_rcRefresh.y + m_rcRefresh.h) * s);
            LiquidGlass::DrawGlassPill(ctx, rr, 9.0f * s, m_hoverRefresh, false, accentCol, m_theme.dark, s);
            if (m_smallFmt) {
                ctx->DrawTextW(L"刷新", 2, m_smallFmt.get(), rr, textB.get());
            }
        }

        const auto bmpProps = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));

        if (m_bgApps.empty()) {
            const D2D1_RECT_F emptyRc =
                D2D1::RectF(m_rcListViewport.x * s, m_rcListViewport.y * s,
                            (m_rcListViewport.x + m_rcListViewport.w) * s,
                            (m_rcListViewport.y + m_rcListViewport.h) * s);
            LiquidGlass::DrawGlassCard(ctx, emptyRc, 14.0f * s, false, m_theme.dark, s);
            if (m_smallFmt) {
                const wchar_t* msg = L"当前没有检测到驻留系统托盘的第三方后台应用";
                ctx->DrawTextW(msg, static_cast<UINT32>(wcslen(msg)), m_smallFmt.get(), emptyRc, subB.get());
            }
        } else {
            const D2D1_RECT_F clipRc = D2D1::RectF(
                (m_rcListViewport.x - 2.0f) * s, m_rcListViewport.y * s,
                (m_rcListViewport.x + m_rcListViewport.w + 2.0f) * s,
                (m_rcListViewport.y + m_rcListViewport.h) * s);
            ctx->PushAxisAlignedClip(clipRc, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

            for (size_t i = 0; i < m_trayHits.size(); ++i) {
                const auto& hit = m_trayHits[i];
                if (hit.appIndex >= m_bgApps.size()) continue;
                const auto& app = m_bgApps[hit.appIndex];
                const auto& r = hit.cardRc;
                const bool hov = (static_cast<int>(i) == m_hoverTray);
                const bool pinned = m_callbacks.isTrayAppPinned && m_callbacks.isTrayAppPinned(app.pinKey);

                const D2D1_RECT_F dr = D2D1::RectF(r.x * s, r.y * s, (r.x + r.w) * s, (r.y + r.h) * s);
                LiquidGlass::DrawGlassPill(ctx, dr, 11.0f * s, hov && !m_hoverPin, false, accentCol,
                                           m_theme.dark, s);

                // 恢复后台应用原始彩色高清图标！
                const auto& ico = !app.colorIcon.Empty() ? app.colorIcon
                                                         : (m_theme.dark ? app.monoWhiteIcon : app.monoDarkIcon);
                if (!ico.Empty()) {
                    winrt::com_ptr<ID2D1Bitmap1> bmp;
                    if (SUCCEEDED(ctx->CreateBitmap(
                            D2D1::SizeU(static_cast<UINT32>(ico.width), static_cast<UINT32>(ico.height)),
                            ico.bgra.data(), static_cast<UINT32>(ico.width) * 4, bmpProps, bmp.put())) &&
                        bmp) {
                        const float icoSz = 18.0f * s;
                        const float ix = (r.x + 9.0f) * s;
                        const float iy = (r.y + r.h * 0.5f) * s - icoSz * 0.5f;
                        const D2D1_RECT_F dst = D2D1::RectF(ix, iy, ix + icoSz, iy + icoSz);
                        ctx->DrawBitmap(bmp.get(), &dst, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                    }
                } else {
                    ctx->FillEllipse(
                        D2D1::Ellipse(D2D1::Point2F((r.x + 16.0f) * s, (r.y + r.h * 0.5f) * s), 3.5f * s,
                                      3.5f * s),
                        dotB.get());
                }

                if (m_itemFmt) {
                    ctx->DrawTextW(app.name.c_str(), static_cast<UINT32>(app.name.size()), m_itemFmt.get(),
                                   D2D1::RectF((r.x + 32.0f) * s, r.y * s, (hit.pinRc.x - 2.0f) * s,
                                               (r.y + r.h) * s),
                                   textB.get());
                }

                // 右侧「固定到顶部菜单栏」图钉按钮
                const bool pinHov = (hov && m_hoverPin);
                const D2D1_RECT_F pr = D2D1::RectF(hit.pinRc.x * s, hit.pinRc.y * s,
                                                   (hit.pinRc.x + hit.pinRc.w) * s,
                                                   (hit.pinRc.y + hit.pinRc.h) * s);
                if (pinned || pinHov) {
                    LiquidGlass::DrawGlassPill(ctx, pr, 7.0f * s, pinHov, pinned, accentCol, m_theme.dark, s);
                }
                const float pcx = (hit.pinRc.x + hit.pinRc.w * 0.5f) * s;
                const float pcy = (hit.pinRc.y + hit.pinRc.h * 0.5f) * s;
                DrawPinVectorGlyph(ctx, pcx, pcy, s, pinned,
                                   pinned ? whiteB.get() : (pinHov ? textB.get() : subB.get()));
            }

            // 滚动条指示器（后台应用超出可视区时自动显示）
            const float maxSc = MaxListScrollDip();
            if (maxSc > 1.0f) {
                const float viewH = m_rcListViewport.h;
                const float thumbH = std::max(26.0f, viewH * (viewH / (viewH + maxSc)));
                const float thumbY =
                    m_rcListViewport.y + (viewH - thumbH) * (m_scrollDip / maxSc);
                const float sx = (m_rcListViewport.x + m_rcListViewport.w - 4.0f) * s;
                ctx->FillRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(sx, thumbY * s, sx + 3.5f * s, (thumbY + thumbH) * s),
                                      1.8f * s, 1.8f * s),
                    scrollB.get());
            }

            ctx->PopAxisAlignedClip();
        }

        if (m_titleFmt) {
            const wchar_t* subHdr = L"常用系统操作  ·  点击右侧图钉可固定到顶栏";
            ctx->DrawTextW(subHdr, static_cast<UINT32>(wcslen(subHdr)), m_smallFmt.get(),
                           D2D1::RectF(14.0f * s, 256.0f * s, (kPanelW - 14.0f) * s, 276.0f * s), subB.get());
        }
        for (size_t i = 0; i < m_tiles.size(); ++i) {
            const auto& t = m_tiles[i];
            const D2D1_RECT_F tr =
                D2D1::RectF(t.rc.x * s, t.rc.y * s, (t.rc.x + t.rc.w) * s, (t.rc.y + t.rc.h) * s);
            LiquidGlass::DrawGlassPill(ctx, tr, 13.0f * s, static_cast<int>(i) == m_hoverTile, false,
                                       accentCol, m_theme.dark, s);
            if (m_centerFmt) {
                ctx->DrawTextW(t.label.c_str(), static_cast<UINT32>(t.label.size()), m_centerFmt.get(), tr,
                               textB.get());
            }
        }

        const D2D1_RECT_F fr = D2D1::RectF(m_rcFooter.x * s, m_rcFooter.y * s,
                                           (m_rcFooter.x + m_rcFooter.w) * s,
                                           (m_rcFooter.y + m_rcFooter.h) * s);
        LiquidGlass::DrawGlassPill(ctx, fr, 12.0f * s, m_hoverFooter, tbHidden, accentCol, m_theme.dark, s);
        if (m_centerFmt) {
            const wchar_t* ftxt = tbHidden ? L"临时显示 Windows 原生任务栏 (Ctrl+Alt+T)"
                                           : L"隐藏 Windows 原生任务栏 (Ctrl+Alt+T)";
            ctx->DrawTextW(ftxt, static_cast<UINT32>(wcslen(ftxt)), m_centerFmt.get(), fr,
                           tbHidden ? whiteB.get() : textB.get());
        }
    });
}

LRESULT CALLBACK DockTrayPopupWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    DockTrayPopupWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<DockTrayPopupWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<DockTrayPopupWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleMessage(hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT DockTrayPopupWindow::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE && !m_suppressDeactivateHide) Hide();
            return 0;

        case WM_TIMER:
            if (wParam == kTimerTrayAnim) {
                StepPopAnim();
            } else if (wParam == kTimerDeactivateGuard) {
                if (!m_suppressDeactivateHide) {
                    KillTimer(hwnd, kTimerDeactivateGuard);
                    return 0;
                }
                const SHORT keyState = GetAsyncKeyState(VK_LBUTTON);
                const bool leftDown = (keyState & 0x8000) != 0;
                // 低位表示“自上次查询后按下过”，可捕捉两次 100ms 采样之间的快速点击。
                const bool leftPressed = (keyState & 0x0001) != 0;
                if (leftPressed || (leftDown && !m_leftButtonWasDown)) {
                    POINT pt{};
                    RECT wr{};
                    if (GetCursorPos(&pt) && GetWindowRect(hwnd, &wr) && !PtInRect(&wr, pt)) {
                        Hide();
                        return 0;
                    }
                }
                m_leftButtonWasDown = leftDown;
            }
            return 0;

        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) {
                Hide();
                return 0;
            }
            break;

        case WM_MOUSEWHEEL: {
            const float maxSc = MaxListScrollDip();
            if (maxSc > 1.0f) {
                const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
                m_scrollDip = mathx::Clamp(m_scrollDip - (delta > 0 ? 38.0f : -38.0f), 0.0f, maxSc);
                RebuildVisibleTrayRects();
                Redraw();
            }
            return 0;
        }

        case WM_MOUSEMOVE: {
            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            int ht = -1, hq = -1;
            bool hp = false;
            if (m_rcListViewport.Contains(lx, ly)) {
                for (size_t i = 0; i < m_trayHits.size(); ++i) {
                    if (m_trayHits[i].cardRc.Contains(lx, ly)) {
                        ht = static_cast<int>(i);
                        hp = m_trayHits[i].pinRc.Contains(lx, ly);
                        break;
                    }
                }
            }
            for (size_t i = 0; i < m_tiles.size(); ++i) {
                if (m_tiles[i].rc.Contains(lx, ly)) {
                    hq = static_cast<int>(i);
                    break;
                }
            }
            const bool hc = m_rcCollapse.Contains(lx, ly);
            const bool hr = m_rcRefresh.Contains(lx, ly);
            const bool hf = m_rcFooter.Contains(lx, ly);
            if (ht != m_hoverTray || hp != m_hoverPin || hq != m_hoverTile || hc != m_hoverCollapse ||
                hr != m_hoverRefresh || hf != m_hoverFooter) {
                m_hoverTray = ht;
                m_hoverPin = hp;
                m_hoverTile = hq;
                m_hoverCollapse = hc;
                m_hoverRefresh = hr;
                m_hoverFooter = hf;
                Redraw();
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;

            if (m_rcCollapse.Contains(lx, ly)) {
                if (m_callbacks.onToggleTrayCollapsed) m_callbacks.onToggleTrayCollapsed();
                Redraw();
                return 0;
            }
            if (m_rcRefresh.Contains(lx, ly)) {
                RefreshIcons();
                Redraw();
                return 0;
            }
            if (m_rcFooter.Contains(lx, ly)) {
                Hide();
                if (m_callbacks.onToggleNativeTaskbar) m_callbacks.onToggleNativeTaskbar();
                return 0;
            }
            if (m_rcListViewport.Contains(lx, ly)) {
                for (const auto& hit : m_trayHits) {
                    if (!hit.cardRc.Contains(lx, ly) || hit.appIndex >= m_bgApps.size()) continue;
                    const BackgroundTrayApp chosen = m_bgApps[hit.appIndex];
                    if (hit.pinRc.Contains(lx, ly)) {
                        if (m_callbacks.onTogglePinTrayApp) m_callbacks.onTogglePinTrayApp(chosen.pinKey);
                        RefreshIcons();
                        Redraw();
                        return 0;
                    }
                    Hide();
                    TrayBridge::ActivateOrLaunchBackgroundApp(chosen);
                    return 0;
                }
            }
            for (const auto& t : m_tiles) {
                if (t.rc.Contains(lx, ly)) {
                    Hide();
                    switch (t.id) {
                        case 1:
                            if (m_callbacks.onOpenWifiPanel) m_callbacks.onOpenWifiPanel();
                            break;
                        case 2:
                            if (m_callbacks.onOpenBluetoothPanel) m_callbacks.onOpenBluetoothPanel();
                            break;
                        case 3:
                            if (m_callbacks.onOpenControlCenter) m_callbacks.onOpenControlCenter();
                            break;
                        case 4:
                            if (m_callbacks.onOpenNotificationCenter) m_callbacks.onOpenNotificationCenter();
                            break;
                        case 5:
                            Launcher::LaunchAsync(L"%WINDIR%\\System32\\Taskmgr.exe");
                            break;
                        case 6:
                            Launcher::LaunchAsync(L"ms-settings:");
                            break;
                    }
                    return 0;
                }
            }
            return 0;
        }

        case WM_RBUTTONUP: {
            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            if (m_rcListViewport.Contains(lx, ly)) {
                for (const auto& hit : m_trayHits) {
                    if (!hit.cardRc.Contains(lx, ly) || hit.appIndex >= m_bgApps.size()) continue;
                    const BackgroundTrayApp chosen = m_bgApps[hit.appIndex];
                    // 原生菜单会让目标应用/系统溢出窗口抢走激活，这里暂时忽略
                    // WA_INACTIVE 自动关闭，等用户左键点击抽屉外部后再关闭。
                    m_suppressDeactivateHide = true;
                    m_leftButtonWasDown = false;
                    SetTimer(hwnd, kTimerDeactivateGuard, 100, nullptr);
                    POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                    ClientToScreen(hwnd, &pt);
                    // 右键透传给托盘应用本身，恢复 Windows 原生托盘右键菜单。
                    if (!TrayBridge::ShowNativeTrayMenu(chosen, pt.x, pt.y)) {
                        m_suppressDeactivateHide = false;
                        KillTimer(hwnd, kTimerDeactivateGuard);
                    }
                    return 0;
                }
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
