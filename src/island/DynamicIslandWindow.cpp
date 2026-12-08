#include "pch.h"

#include "core/MathUtil.h"
#include "island/DynamicIslandWindow.h"
#include "render/CompositionHost.h"
#include "render/GraphicsDevice.h"
#include "ui/MacIcons.h"

namespace {

constexpr wchar_t kIslandClass[] = L"MacDockDynamicIslandV31";
constexpr UINT_PTR kTimerIslandAnim = 701;
constexpr UINT_PTR kTimerIslandIdle = 702;

constexpr float kCanvasWDip = 420.0f;
constexpr float kCanvasHDip = 178.0f;

}  // namespace

DynamicIslandWindow::~DynamicIslandWindow() {
    if (m_hwnd) {
        KillTimer(m_hwnd, kTimerIslandAnim);
        KillTimer(m_hwnd, kTimerIslandIdle);
        DestroyWindow(m_hwnd);
    }
}

void DynamicIslandWindow::Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx,
                                     MediaSession& media, Callbacks callbacks) {
    m_host = &host;
    m_gfx = &gfx;
    m_media = &media;
    m_callbacks = std::move(callbacks);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_HAND);
    wc.lpfnWndProc = &DynamicIslandWindow::WndProc;
    wc.lpszClassName = kIslandClass;
    RegisterClassExW(&wc);

    m_hwnd = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, kIslandClass,
        L"MacDockDynamicIsland", WS_POPUP, 0, 0, 420, 178, nullptr, nullptr, hInst, this);
    if (!m_hwnd) return;

    const auto& c = host.GetCompositor();
    m_target = host.CreateWindowTarget(m_hwnd, true);
    m_root = c.CreateContainerVisual();
    m_root.RelativeSizeAdjustment({1.0f, 1.0f});
    m_canvas = c.CreateSpriteVisual();
    // 重要：不得对显式设置 Size 的 m_canvas 启用 RelativeSizeAdjustment(1,1)，否则实际尺寸会被累加为 winW + canvasW 导致右侧裁切！
    m_canvas.RelativeSizeAdjustment({0.0f, 0.0f});
    m_root.Children().InsertAtTop(m_canvas);
    m_target.Root(m_root);
}

void DynamicIslandWindow::Configure(bool enabled, const std::wstring& style, bool takeOverNotifications,
                                    HMONITOR monitor, float dpiScale, const Theme& theme,
                                    bool menuBarEnabled) {
    m_enabled = enabled;
    m_notchMode = (style == L"notch");
    m_takeOverNotifications = takeOverNotifications;
    m_menuBarEnabled = menuBarEnabled;
    m_monitor = monitor ? monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    m_dpiScale = std::max(1.0f, dpiScale);
    m_theme = theme;

    if (!m_hwnd) return;
    if (!m_enabled) {
        StopAnimTimer();
        KillTimer(m_hwnd, kTimerIslandIdle);
        m_showingNotif = false;
        m_winShown = false;
        ShowWindow(m_hwnd, SW_HIDE);
        m_surface = nullptr;
        if (m_canvas) m_canvas.Brush(nullptr);
        return;
    }

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(m_monitor, &mi);
    m_monLeftPx = mi.rcMonitor.left;
    m_monTopPx = mi.rcMonitor.top;
    m_monWidthPx = std::max(320, static_cast<int>(mi.rcMonitor.right - mi.rcMonitor.left));

    m_canvasWidthDip = kCanvasWDip;
    m_canvasHeightDip = kCanvasHDip;
    m_canvasWidthPx = static_cast<int>(std::ceil(m_canvasWidthDip * m_dpiScale));
    m_canvasHeightPx = static_cast<int>(std::ceil(m_canvasHeightDip * m_dpiScale));

    if (!m_surface) {
        m_surface = m_host->CreateDrawingSurface(m_canvasWidthPx, m_canvasHeightPx);
        auto sb = m_host->GetCompositor().CreateSurfaceBrush(m_surface);
        sb.Stretch(wuc::CompositionStretch::Fill);
        m_canvas.Brush(sb);
    } else {
        m_surface.Resize({m_canvasWidthPx, m_canvasHeightPx});
    }

    if (m_gfx && m_gfx->DWriteFactory()) {
        auto makeFmt = [&](float pt, DWRITE_FONT_WEIGHT wt, DWRITE_TEXT_ALIGNMENT align) {
            winrt::com_ptr<IDWriteTextFormat> f;
            m_gfx->DWriteFactory()->CreateTextFormat(L"Microsoft YaHei UI", nullptr, wt,
                                                     DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                     pt * m_dpiScale, L"zh-CN", f.put());
            if (f) {
                f->SetTextAlignment(align);
                f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                winrt::com_ptr<IDWriteInlineObject> ell;
                if (SUCCEEDED(m_gfx->DWriteFactory()->CreateEllipsisTrimmingSign(f.get(), ell.put()))) {
                    f->SetTrimming(&trim, ell.get());
                }
            }
            return f;
        };
        m_titleFmt = makeFmt(12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING);
        m_subFmt = makeFmt(10.8f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING);
        m_lyricFmt = makeFmt(11.2f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_CENTER);
        m_smallFmt = makeFmt(10.0f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    if (m_media) m_snap = m_media->Snapshot();

    float tw = 0, th = 0, ttop = 0, trad = 0;
    ComputeTargetGeometry(tw, th, ttop, trad);
    m_curW.Snap(tw);
    m_curH.Snap(th);
    m_curTop.Snap(ttop);
    m_curRadius.Snap(trad);

    m_winShown = false;
    m_lastStepMs = GetTickCount64();
    StepPhysics(0.0f);
    Redraw();
    SetTimer(m_hwnd, kTimerIslandIdle, 400, nullptr);
    EnsureAnimTimer(16);
}

void DynamicIslandWindow::EnsureAnimTimer(UINT intervalMs) {
    if (!m_hwnd) return;
    if (m_animTimerMs == intervalMs) return;
    m_animTimerMs = intervalMs;
    m_lastStepMs = GetTickCount64();
    SetTimer(m_hwnd, kTimerIslandAnim, intervalMs, nullptr);
}

void DynamicIslandWindow::StopAnimTimer() {
    if (m_hwnd && m_animTimerMs != 0) {
        KillTimer(m_hwnd, kTimerIslandAnim);
    }
    m_animTimerMs = 0;
}

void DynamicIslandWindow::ApplyTheme(const Theme& theme) {
    m_theme = theme;
    if (m_enabled) Redraw();
}

void DynamicIslandWindow::ShowNotification(const SystemNotificationItem& item) {
    if (!m_enabled || !m_hwnd) return;
    m_notifItem = item;
    m_showingNotif = true;
    m_notifRemainSec = 4.6f;
    EnsureAnimTimer(16);
}

void DynamicIslandWindow::RefreshMedia() {
    if (!m_enabled || !m_media) return;
    const MediaSnapshot next = m_media->Snapshot();
    const bool changed = (next.hasSession != m_snap.hasSession) || (next.playing != m_snap.playing) ||
                         (next.title != m_snap.title) || (next.currentLyric != m_snap.currentLyric) ||
                         (next.artRevision != m_snap.artRevision);
    m_snap = next;
    if (changed) {
        EnsureAnimTimer(16);
    } else if (m_snap.playing && m_animTimerMs == 0) {
        EnsureAnimTimer(66);
    } else if (m_showingNotif && m_animTimerMs == 0) {
        EnsureAnimTimer(120);
    }
}

void DynamicIslandWindow::ComputeTargetGeometry(float& outWDip, float& outHDip, float& outTopDip,
                                                float& outRadiusDip) const {
    if (m_notchMode) {
        // MacBook 刘海屏形态：严丝合缝贴合屏幕最顶部 y = 0
        outTopDip = 0.0f;
        if (m_showingNotif) {
            outWDip = 366.0f;
            outHDip = 88.0f;
            outRadiusDip = 20.0f;
        } else if (m_pointerInside) {
            outWDip = 362.0f;
            outHDip = 136.0f;
            outRadiusDip = 22.0f;
        } else if (m_snap.hasSession && (m_snap.playing || !m_snap.title.empty())) {
            outWDip = 248.0f;
            outHDip = 30.0f;
            outRadiusDip = 12.0f;
        } else {
            outWDip = 184.0f;
            outHDip = 28.0f;
            outRadiusDip = 11.0f;
        }
    } else {
        // 灵动胶囊形态：悬浮胶囊圆角药丸（若顶部有菜单栏则在菜单栏中居中或微悬于下方）
        outTopDip = m_menuBarEnabled ? 32.0f : 7.0f;
        if (m_showingNotif) {
            outWDip = 366.0f;
            outHDip = 86.0f;
            outRadiusDip = 24.0f;
        } else if (m_pointerInside) {
            outWDip = 362.0f;
            outHDip = 136.0f;
            outRadiusDip = 26.0f;
        } else if (m_snap.hasSession && (m_snap.playing || !m_snap.title.empty())) {
            outWDip = 242.0f;
            outHDip = 34.0f;
            outRadiusDip = 17.0f;
        } else {
            outWDip = 138.0f;
            outHDip = 30.0f;
            outRadiusDip = 15.0f;
        }
    }
}

void DynamicIslandWindow::StepPhysics(float dt) {
    if (!m_enabled || !m_hwnd) return;

    if (m_showingNotif && !m_pointerInside) {
        m_notifRemainSec -= dt;
        if (m_notifRemainSec <= 0.0f) {
            m_showingNotif = false;
        }
    }

    float tw = 0, th = 0, ttop = 0, trad = 0;
    ComputeTargetGeometry(tw, th, ttop, trad);
    m_curW.target = tw;
    m_curH.target = th;
    m_curTop.target = ttop;
    m_curRadius.target = trad;

    const SpringParams sp = SpringParams::FromResponse(0.24f, 0.80f);
    bool geomMoving = false;
    geomMoving |= m_curW.Step(dt, sp, 0.08f);
    geomMoving |= m_curH.Step(dt, sp, 0.08f);
    geomMoving |= m_curTop.Step(dt, sp, 0.08f);
    geomMoving |= m_curRadius.Step(dt, sp, 0.08f);

    if (m_snap.playing) {
        m_wavePhase += dt * 7.2f;
    }

    // 实时同步窗口可点击命中区为当前岛体精确包围盒（预留双侧刘海凹耳与投影余量，绝不裁切右半边！）
    // 仅在窗口几何变化或首次显示时调用 SetWindowPos，避免音乐播放时 60fps 无效置顶刷屏！
    const float earPadDip = m_notchMode ? 24.0f : 18.0f;
    const int winW = std::min(m_canvasWidthPx,
                              std::max(100, static_cast<int>(std::ceil((m_curW.value + earPadDip * 2.0f) * m_dpiScale))));
    const int winH = std::min(m_canvasHeightPx,
                              std::max(30, static_cast<int>(std::ceil((m_curH.value + m_curTop.value + 16.0f) * m_dpiScale))));
    const int winX = m_monLeftPx + (m_monWidthPx - winW) / 2;
    const int winY = m_monTopPx;
    const bool boundsChanged =
        !m_winShown || winX != m_lastWinX || winY != m_lastWinY || winW != m_lastWinW || winH != m_lastWinH;
    if (boundsChanged) {
        SetWindowPos(m_hwnd, HWND_TOPMOST, winX, winY, winW, winH, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        m_lastWinX = winX;
        m_lastWinY = winY;
        m_lastWinW = winW;
        m_lastWinH = winH;
        m_winShown = true;

        // 保持 Composition 画布精确整数像素居中对齐（零拉伸、零裁切）
        const float offsetX = std::round(static_cast<float>(winW - m_canvasWidthPx) * 0.5f);
        m_canvas.Offset({offsetX, 0.0f, 0.0f});
        m_canvas.Size({static_cast<float>(m_canvasWidthPx), static_cast<float>(m_canvasHeightPx)});
    }

    if (geomMoving || boundsChanged || m_snap.playing || dt == 0.0f) {
        Redraw();
    }

    // 动态帧率调节：尺寸形变动画 60fps；仅声波柱跳动降频至 ~15fps；纯通知倒计时降频至 ~8fps。
    if (geomMoving) {
        EnsureAnimTimer(16);
    } else if (m_snap.playing) {
        EnsureAnimTimer(66);
    } else if (m_showingNotif) {
        EnsureAnimTimer(120);
    } else {
        StopAnimTimer();
    }
}

void DynamicIslandWindow::Redraw() {
    if (!m_host || !m_surface) return;
    const float s = m_dpiScale;
    const float islandW = m_curW.value * s;
    const float islandH = m_curH.value * s;
    const float topY = m_curTop.value * s;
    const float rad = std::min(m_curRadius.value * s, islandH * 0.5f);
    const float cx = (m_canvasWidthDip * 0.5f) * s;
    const float x0 = cx - islandW * 0.5f;
    const float x1 = cx + islandW * 0.5f;
    const float y1 = topY + islandH;

    m_host->Draw(m_surface, m_canvasWidthPx, m_canvasHeightPx, [&](ID2D1DeviceContext* ctx) {
        ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

        winrt::com_ptr<ID2D1SolidColorBrush> blackB, rimB, shadowB, whiteB, subB, pinkB, accentB, hoverB,
            lensB, dotB;
        ctx->CreateSolidColorBrush(D2D1::ColorF(0.04f, 0.045f, 0.055f, 0.97f), blackB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f), rimB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.28f), shadowB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(0.98f, 0.98f, 1.0f, 0.98f), whiteB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(0.76f, 0.78f, 0.84f, 0.80f), subB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(0.98f, 0.30f, 0.48f, 0.96f), pinkB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.96f), accentB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.15f), hoverB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(0.10f, 0.12f, 0.18f, 1.0f), lensB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(48 / 255.0f, 209 / 255.0f, 88 / 255.0f, 0.95f), dotB.put());

        // 1. 绘制岛体轮廓：刘海屏模式（带顶部凹耳贝塞尔曲线）vs 灵动胶囊模式
        if (m_notchMode && topY < 1.0f) {
            winrt::com_ptr<ID2D1Factory> factory;
            ctx->GetFactory(factory.put());
            winrt::com_ptr<ID2D1PathGeometry> notchGeo;
            if (factory) factory->CreatePathGeometry(notchGeo.put());
            winrt::com_ptr<ID2D1GeometrySink> sink;
            if (notchGeo && SUCCEEDED(notchGeo->Open(sink.put()))) {
                const float ear = 9.0f * s;
                const float br = std::min(rad, islandH * 0.48f);
                sink->BeginFigure(D2D1::Point2F(x0 - ear, 0.0f), D2D1_FIGURE_BEGIN_FILLED);
                // 左侧顶部凹耳
                sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(x0 - ear * 0.25f, 0.0f),
                                                    D2D1::Point2F(x0, ear * 0.25f),
                                                    D2D1::Point2F(x0, ear)));
                sink->AddLine(D2D1::Point2F(x0, y1 - br));
                sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(x0, y1 - br * 0.42f),
                                                    D2D1::Point2F(x0 + br * 0.42f, y1),
                                                    D2D1::Point2F(x0 + br, y1)));
                sink->AddLine(D2D1::Point2F(x1 - br, y1));
                sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(x1 - br * 0.42f, y1),
                                                    D2D1::Point2F(x1, y1 - br * 0.42f),
                                                    D2D1::Point2F(x1, y1 - br)));
                sink->AddLine(D2D1::Point2F(x1, ear));
                // 右侧顶部凹耳
                sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(x1, ear * 0.25f),
                                                    D2D1::Point2F(x1 + ear * 0.25f, 0.0f),
                                                    D2D1::Point2F(x1 + ear, 0.0f)));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                sink->Close();

                ctx->FillGeometry(notchGeo.get(), blackB.get());
                ctx->DrawGeometry(notchGeo.get(), rimB.get(), std::max(1.0f, 0.9f * s));
            }
        } else {
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(x0, topY + 2.5f * s, x1, y1 + 3.0f * s), rad, rad),
                shadowB.get());
            const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(D2D1::RectF(x0, topY, x1, y1), rad, rad);
            ctx->FillRoundedRectangle(rr, blackB.get());
            ctx->DrawRoundedRectangle(rr, rimB.get(), std::max(1.0f, 1.0f * s));
        }

        // 裁剪岛内内容，过渡动画期间丝滑无溢出
        ctx->PushAxisAlignedClip(D2D1::RectF(x0 + 4.0f * s, topY, x1 - 4.0f * s, y1),
                                 D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        if (m_showingNotif && islandH > 58.0f * s) {
            // ---- 状态 A：灵动岛系统通知独占展开卡片 ----
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(x0 + 14.0f * s, topY + 18.0f * s, x0 + 54.0f * s,
                                              topY + 58.0f * s),
                                  11.0f * s, 11.0f * s),
                accentB.get());
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x0 + 34.0f * s, topY + 35.0f * s), 7.5f * s, 8.0f * s),
                             whiteB.get());
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(x0 + 24.0f * s, topY + 41.0f * s, x0 + 44.0f * s,
                                              topY + 44.5f * s),
                                  1.8f * s, 1.8f * s),
                whiteB.get());

            const std::wstring appHdr =
                (m_notifItem.appName.empty() ? L"系统通知" : m_notifItem.appName) + L" · 灵动岛实时提醒";
            if (m_subFmt) {
                ctx->DrawTextW(appHdr.c_str(), static_cast<UINT32>(appHdr.size()), m_subFmt.get(),
                               D2D1::RectF(x0 + 64.0f * s, topY + 12.0f * s, x1 - 36.0f * s, topY + 30.0f * s),
                               accentB.get());
            }
            const std::wstring title = m_notifItem.title.empty() ? L"收到新通知" : m_notifItem.title;
            if (m_titleFmt) {
                ctx->DrawTextW(title.c_str(), static_cast<UINT32>(title.size()), m_titleFmt.get(),
                               D2D1::RectF(x0 + 64.0f * s, topY + 30.0f * s, x1 - 24.0f * s, topY + 51.0f * s),
                               whiteB.get());
            }
            if (m_subFmt && !m_notifItem.body.empty()) {
                ctx->DrawTextW(m_notifItem.body.c_str(), static_cast<UINT32>(m_notifItem.body.size()),
                               m_subFmt.get(),
                               D2D1::RectF(x0 + 64.0f * s, topY + 51.0f * s, x1 - 18.0f * s, topY + 74.0f * s),
                               subB.get());
            }

            // 右上角关闭按钮
            const float closeX = x1 - 20.0f * s;
            const float closeY = topY + 20.0f * s;
            if (m_hoverZone == HitZone::CloseNotif) {
                ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(closeX, closeY), 9.0f * s, 9.0f * s),
                                 hoverB.get());
            }
            const float d = 3.5f * s;
            ctx->DrawLine(D2D1::Point2F(closeX - d, closeY - d), D2D1::Point2F(closeX + d, closeY + d),
                          subB.get(), 1.4f * s);
            ctx->DrawLine(D2D1::Point2F(closeX + d, closeY - d), D2D1::Point2F(closeX - d, closeY + d),
                          subB.get(), 1.4f * s);
        } else if (m_pointerInside && islandH > 90.0f * s) {
            // ---- 状态 B：鼠标悬停展开完整音乐与歌词控台 ----
            const D2D1_RECT_F artRc =
                D2D1::RectF(x0 + 16.0f * s, topY + 16.0f * s, x0 + 68.0f * s, topY + 68.0f * s);
            const D2D1_ROUNDED_RECT artRR = D2D1::RoundedRect(artRc, 12.0f * s, 12.0f * s);
            bool drewArt = false;
            if (!m_snap.albumArt.Empty()) {
                const auto props = D2D1::BitmapProperties1(
                    D2D1_BITMAP_OPTIONS_NONE,
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
                winrt::com_ptr<ID2D1Bitmap1> bmp;
                if (SUCCEEDED(ctx->CreateBitmap(
                        D2D1::SizeU(static_cast<UINT32>(m_snap.albumArt.width),
                                    static_cast<UINT32>(m_snap.albumArt.height)),
                        m_snap.albumArt.bgra.data(), static_cast<UINT32>(m_snap.albumArt.width) * 4, props,
                        bmp.put())) &&
                    bmp) {
                    winrt::com_ptr<ID2D1BitmapBrush1> bb;
                    if (SUCCEEDED(ctx->CreateBitmapBrush(bmp.get(), bb.put())) && bb) {
                        const float sx = (artRc.right - artRc.left) / m_snap.albumArt.width;
                        const float sy = (artRc.bottom - artRc.top) / m_snap.albumArt.height;
                        bb->SetTransform(D2D1::Matrix3x2F::Scale(sx, sy) *
                                         D2D1::Matrix3x2F::Translation(artRc.left, artRc.top));
                        bb->SetInterpolationMode1(D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                        ctx->FillRoundedRectangle(artRR, bb.get());
                        drewArt = true;
                    }
                }
            }
            if (!drewArt) {
                ctx->FillRoundedRectangle(artRR, pinkB.get());
                MacIcons::DrawSpeaker(ctx, x0 + 42.0f * s, topY + 42.0f * s, 20.0f * s, whiteB.get(),
                                      whiteB.get(), 0.9f, false);
            }

            const std::wstring title =
                (m_snap.hasSession && !m_snap.title.empty()) ? m_snap.title : L"灵动岛 · 点击启动音乐软件";
            const std::wstring artist =
                m_snap.hasSession ? (!m_snap.artist.empty() ? (m_snap.artist + L" · " + m_snap.sourceApp)
                                                            : m_snap.sourceApp)
                                  : L"自动联动网易云 / QQ音乐 / Spotify 实时歌词";
            if (m_titleFmt) {
                ctx->DrawTextW(title.c_str(), static_cast<UINT32>(title.size()), m_titleFmt.get(),
                               D2D1::RectF(x0 + 80.0f * s, topY + 18.0f * s, x1 - 54.0f * s, topY + 40.0f * s),
                               whiteB.get());
            }
            if (m_subFmt) {
                ctx->DrawTextW(artist.c_str(), static_cast<UINT32>(artist.size()), m_subFmt.get(),
                               D2D1::RectF(x0 + 80.0f * s, topY + 41.0f * s, x1 - 54.0f * s, topY + 60.0f * s),
                               subB.get());
            }

            // 右上角动态频谱柱
            for (int b = 0; b < 5; ++b) {
                const float amp = m_snap.playing
                                      ? (0.30f + 0.70f * std::fabs(std::sin(m_wavePhase + b * 0.95f)))
                                      : 0.25f;
                const float bh = (5.0f + 13.0f * amp) * s;
                const float bx = x1 - (42.0f - b * 5.5f) * s;
                const float by = topY + 38.0f * s;
                ctx->FillRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(bx, by - bh * 0.5f, bx + 3.2f * s, by + bh * 0.5f),
                                      1.6f * s, 1.6f * s),
                    pinkB.get());
            }

            // 同步歌词行
            if (m_lyricFmt) {
                std::wstring lyr = L"♪ 点击封面或标题直接唤起音乐播放器";
                if (!m_snap.currentLyric.empty()) lyr = L"♪ " + m_snap.currentLyric;
                else if (m_snap.lyricsLoading) lyr = L"♪ 正在从网易云音乐极速同步歌词…";
                ctx->DrawTextW(lyr.c_str(), static_cast<UINT32>(lyr.size()), m_lyricFmt.get(),
                               D2D1::RectF(x0 + 18.0f * s, topY + 72.0f * s, x1 - 18.0f * s, topY + 94.0f * s),
                               m_snap.hasSyncedLyrics ? pinkB.get() : subB.get());
            }

            // 底部切歌与播放控制按钮
            const float btnCy = topY + 114.0f * s;
            auto drawCtrl = [&](HitZone z, float offsetDip) {
                const float bcx = cx + offsetDip * s;
                if (m_hoverZone == z) {
                    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(bcx, btnCy), 15.0f * s, 15.0f * s),
                                     hoverB.get());
                }
                if (z == HitZone::Prev) MacIcons::DrawMediaPrev(ctx, bcx, btnCy, 15.0f * s, whiteB.get());
                else if (z == HitZone::Next) MacIcons::DrawMediaNext(ctx, bcx, btnCy, 15.0f * s, whiteB.get());
                else if (m_snap.playing) MacIcons::DrawMediaPause(ctx, bcx, btnCy, 17.0f * s, whiteB.get());
                else MacIcons::DrawMediaPlay(ctx, bcx, btnCy, 17.0f * s, whiteB.get());
            };
            drawCtrl(HitZone::Prev, -48.0f);
            drawCtrl(HitZone::PlayPause, 0.0f);
            drawCtrl(HitZone::Next, 48.0f);
        } else if (m_snap.hasSession && (m_snap.playing || !m_snap.title.empty())) {
            // ---- 状态 C：紧凑态音乐播放（左侧真实专辑圆封面 + 中间同步歌词/歌名 + 右侧动态声波）----
            const float cy = topY + islandH * 0.5f;
            const float artR = std::max(8.5f * s, islandH * 0.35f);
            const float artCx = x0 + 16.0f * s;
            bool drewMiniArt = false;
            if (!m_snap.albumArt.Empty()) {
                const auto props = D2D1::BitmapProperties1(
                    D2D1_BITMAP_OPTIONS_NONE,
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
                winrt::com_ptr<ID2D1Bitmap1> bmp;
                if (SUCCEEDED(ctx->CreateBitmap(
                        D2D1::SizeU(static_cast<UINT32>(m_snap.albumArt.width),
                                    static_cast<UINT32>(m_snap.albumArt.height)),
                        m_snap.albumArt.bgra.data(), static_cast<UINT32>(m_snap.albumArt.width) * 4, props,
                        bmp.put())) &&
                    bmp) {
                    winrt::com_ptr<ID2D1BitmapBrush1> bb;
                    if (SUCCEEDED(ctx->CreateBitmapBrush(bmp.get(), bb.put())) && bb) {
                        const float dia = artR * 2.0f;
                        bb->SetTransform(D2D1::Matrix3x2F::Scale(dia / m_snap.albumArt.width,
                                                                 dia / m_snap.albumArt.height) *
                                         D2D1::Matrix3x2F::Translation(artCx - artR, cy - artR));
                        bb->SetInterpolationMode1(D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(artCx, cy), artR, artR), bb.get());
                        drewMiniArt = true;
                    }
                }
            }
            if (!drewMiniArt) {
                ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(artCx, cy), artR, artR), pinkB.get());
                ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(artCx, cy), artR * 0.30f, artR * 0.30f), blackB.get());
            }

            const std::wstring compactTxt =
                !m_snap.currentLyric.empty() ? m_snap.currentLyric : m_snap.title;
            if (m_smallFmt) {
                ctx->DrawTextW(compactTxt.c_str(), static_cast<UINT32>(compactTxt.size()), m_smallFmt.get(),
                               D2D1::RectF(x0 + 30.0f * s, topY, x1 - 34.0f * s, y1), whiteB.get());
            }

            for (int b = 0; b < 4; ++b) {
                const float amp = m_snap.playing
                                      ? (0.28f + 0.72f * std::fabs(std::sin(m_wavePhase + b * 1.1f)))
                                      : 0.25f;
                const float bh = (4.0f + 9.0f * amp) * s;
                const float bx = x1 - (26.0f - b * 4.5f) * s;
                ctx->FillRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(bx, cy - bh * 0.5f, bx + 2.6f * s, cy + bh * 0.5f),
                                      1.3f * s, 1.3f * s),
                    pinkB.get());
            }
        } else {
            // ---- 状态 D：静默待机镜头态 ----
            const float cy = topY + islandH * 0.5f;
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x1 - 20.0f * s, cy), 4.5f * s, 4.5f * s), lensB.get());
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x0 + 18.0f * s, cy), 2.8f * s, 2.8f * s), dotB.get());
        }

        ctx->PopAxisAlignedClip();
    });
}

DynamicIslandWindow::HitZone DynamicIslandWindow::HitTest(float localDipX, float localDipY) const {
    const float top = m_curTop.value;
    if (localDipY < top || localDipY > top + m_curH.value) return HitZone::None;

    if (m_showingNotif && m_curH.value > 58.0f) {
        const float rightEdge = m_curW.value;
        if (localDipX >= rightEdge - 36.0f && localDipY <= top + 36.0f) return HitZone::CloseNotif;
        return HitZone::Body;
    }

    if (m_pointerInside && m_curH.value > 90.0f) {
        const float cx = m_curW.value * 0.5f;
        const float btnY = top + 114.0f;
        if (std::fabs(localDipY - btnY) <= 18.0f) {
            if (std::fabs(localDipX - (cx - 48.0f)) <= 18.0f) return HitZone::Prev;
            if (std::fabs(localDipX - cx) <= 20.0f) return HitZone::PlayPause;
            if (std::fabs(localDipX - (cx + 48.0f)) <= 18.0f) return HitZone::Next;
        }
    }
    return HitZone::Body;
}

LRESULT CALLBACK DynamicIslandWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    DynamicIslandWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<DynamicIslandWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<DynamicIslandWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleMessage(hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT DynamicIslandWindow::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_TIMER:
            if (wParam == kTimerIslandAnim) {
                const ULONGLONG now = GetTickCount64();
                const float dt =
                    (m_lastStepMs == 0)
                        ? 0.016f
                        : mathx::Clamp(static_cast<float>(now - m_lastStepMs) / 1000.0f, 0.004f, 0.12f);
                m_lastStepMs = now;
                StepPhysics(dt);
            } else if (wParam == kTimerIslandIdle) {
                RefreshMedia();
            }
            return 0;

        case WM_MOUSEMOVE: {
            if (!m_pointerInside) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                m_pointerInside = true;
                EnsureAnimTimer(16);
            }
            RECT wr{};
            GetWindowRect(hwnd, &wr);
            const float winWDip = static_cast<float>(wr.right - wr.left) / m_dpiScale;
            const float padLeftDip = (winWDip - m_curW.value) * 0.5f;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padLeftDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale;
            const HitZone hz = HitTest(lx, ly);
            if (hz != m_hoverZone) {
                m_hoverZone = hz;
                Redraw();
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            m_pointerInside = false;
            m_hoverZone = HitZone::None;
            EnsureAnimTimer(16);
            return 0;

        case WM_LBUTTONUP: {
            RECT wr{};
            GetWindowRect(hwnd, &wr);
            const float winWDip = static_cast<float>(wr.right - wr.left) / m_dpiScale;
            const float padLeftDip = (winWDip - m_curW.value) * 0.5f;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padLeftDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale;
            const HitZone hz = HitTest(lx, ly);

            if (hz == HitZone::CloseNotif) {
                m_showingNotif = false;
                EnsureAnimTimer(16);
            } else if (m_showingNotif && hz == HitZone::Body) {
                m_showingNotif = false;
                EnsureAnimTimer(16);
                if (m_callbacks.onOpenNotificationCenter) m_callbacks.onOpenNotificationCenter();
            } else if (hz == HitZone::Prev && m_media) {
                m_media->PrevTrack();
                m_media->RequestRefresh();
            } else if (hz == HitZone::PlayPause && m_media) {
                m_media->TogglePlayPause();
                m_snap.playing = !m_snap.playing;
                Redraw();
            } else if (hz == HitZone::Next && m_media) {
                m_media->NextTrack();
                m_media->RequestRefresh();
            } else if (hz == HitZone::Body && m_callbacks.onOpenMusicPlayer) {
                m_callbacks.onOpenMusicPlayer();
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
