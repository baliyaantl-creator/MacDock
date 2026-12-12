#include "pch.h"

#include "core/Log.h"
#include "core/MathUtil.h"
#include "render/CompositionHost.h"
#include "render/GraphicsDevice.h"
#include "shell/Launcher.h"
#include "stage/StageManager.h"
#include "ui/MacAppIcons.h"

#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif

namespace {

constexpr wchar_t kStageStripClass[] = L"MacDockStageManagerStrip";
constexpr wchar_t kStageTriggerClass[] = L"MacDockStageManagerTrigger";

std::mutex g_stageMutex;
std::vector<HWND> g_stageHiddenHwnds;

void SyncGlobalHiddenSet(const std::unordered_set<HWND>& hwnds) {
    std::lock_guard<std::mutex> lock(g_stageMutex);
    g_stageHiddenHwnds.assign(hwnds.begin(), hwnds.end());
}

IconBitmap CaptureWindowThumb(HWND hwnd, bool allowPrintWindow) {
    if (!hwnd || !IsWindow(hwnd) || IsIconic(hwnd) || !IsWindowVisible(hwnd)) return {};
    RECT wr{};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &wr, sizeof(wr)))) {
        if (!GetWindowRect(hwnd, &wr)) return {};
    }
    const int srcW = wr.right - wr.left;
    const int srcH = wr.bottom - wr.top;
    if (srcW < 60 || srcH < 45) return {};

    constexpr int kMaxW = 280;
    const float scale = std::min(1.0f, static_cast<float>(kMaxW) / static_cast<float>(srcW));
    const int dstW = std::max(48, static_cast<int>(std::lround(srcW * scale)));
    const int dstH = std::max(36, static_cast<int>(std::lround(srcH * scale)));

    HDC scr = GetDC(nullptr);
    if (!scr) return {};

    BITMAPINFO bmiDst{};
    bmiDst.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmiDst.bmiHeader.biWidth = dstW;
    bmiDst.bmiHeader.biHeight = -dstH;
    bmiDst.bmiHeader.biPlanes = 1;
    bmiDst.bmiHeader.biBitCount = 32;
    bmiDst.bmiHeader.biCompression = BI_RGB;
    void* dstBits = nullptr;
    HDC hdcDst = CreateCompatibleDC(scr);
    HBITMAP hbmDst = CreateDIBSection(scr, &bmiDst, DIB_RGB_COLORS, &dstBits, nullptr, 0);
    if (!hdcDst || !hbmDst || !dstBits) {
        if (hbmDst) DeleteObject(hbmDst);
        if (hdcDst) DeleteDC(hdcDst);
        ReleaseDC(nullptr, scr);
        return {};
    }

    HGDIOBJ oldD = SelectObject(hdcDst, hbmDst);
    SetStretchBltMode(hdcDst, COLORONCOLOR);
    BOOL ok = FALSE;

    // 极速前台路径（< 1.2ms）：前台窗口直接屏幕 StretchBlt 拷贝，零卡顿
    const HWND fg = GetForegroundWindow();
    if (fg == hwnd || GetAncestor(fg, GA_ROOTOWNER) == hwnd) {
        ok = StretchBlt(hdcDst, 0, 0, dstW, dstH, scr, wr.left, wr.top, srcW, srcH, SRCCOPY);
    }

    if (!ok && allowPrintWindow) {
        // 避免向刚从托盘唤醒、正在初始化渲染表面或已卡顿的窗口同步发送 PrintWindow 引发死锁
        DWORD_PTR probeRes = 0;
        if (!IsHungAppWindow(hwnd) &&
            SendMessageTimeoutW(hwnd, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 120, &probeRes)) {
            HDC hdcSrc = CreateCompatibleDC(scr);
            HBITMAP hbmSrc = CreateCompatibleBitmap(scr, srcW, srcH);
            if (hdcSrc && hbmSrc) {
                HGDIOBJ oldS = SelectObject(hdcSrc, hbmSrc);
                ok = PrintWindow(hwnd, hdcSrc, PW_RENDERFULLCONTENT);
                if (!ok) ok = PrintWindow(hwnd, hdcSrc, 0);
                if (ok) {
                    StretchBlt(hdcDst, 0, 0, dstW, dstH, hdcSrc, 0, 0, srcW, srcH, SRCCOPY);
                }
                SelectObject(hdcSrc, oldS);
            }
            if (hbmSrc) DeleteObject(hbmSrc);
            if (hdcSrc) DeleteDC(hdcSrc);
        }
    }

    IconBitmap out;
    if (ok) {
        out.width = dstW;
        out.height = dstH;
        out.bgra.resize(static_cast<size_t>(dstW) * dstH * 4);
        std::memcpy(out.bgra.data(), dstBits, out.bgra.size());
    }

    SelectObject(hdcDst, oldD);
    DeleteObject(hbmDst);
    DeleteDC(hdcDst);
    ReleaseDC(nullptr, scr);
    return out;
}

// 绘制 macOS 台前调度标志性的 3D 透视侧倾窗口卡片（左侧略高、右侧内收梯形透视 + 立体投影 + 高光描边）
void DrawTiltedWindowQuad(ID2D1DeviceContext* ctx, const IconBitmap& snap, float x, float y, float w,
                          float h, float taperRightRatio, float alpha, bool hovered,
                          const std::wstring& fallbackTitle, IDWriteTextFormat* tipFmt) {
    const float insetY = h * taperRightRatio;
    const D2D1_POINT_2F pTL = D2D1::Point2F(x, y);
    const D2D1_POINT_2F pTR = D2D1::Point2F(x + w, y + insetY);
    const D2D1_POINT_2F pBR = D2D1::Point2F(x + w, y + h - insetY * 0.82f);
    const D2D1_POINT_2F pBL = D2D1::Point2F(x, y + h);

    winrt::com_ptr<ID2D1Factory> factory;
    ctx->GetFactory(factory.put());
    if (!factory) return;

    auto buildQuadGeo = [&](float ox, float oy) {
        winrt::com_ptr<ID2D1PathGeometry> geo;
        factory->CreatePathGeometry(geo.put());
        winrt::com_ptr<ID2D1GeometrySink> sink;
        if (geo && SUCCEEDED(geo->Open(sink.put()))) {
            sink->BeginFigure(D2D1::Point2F(pTL.x + ox, pTL.y + oy), D2D1_FIGURE_BEGIN_FILLED);
            sink->AddLine(D2D1::Point2F(pTR.x + ox, pTR.y + oy));
            sink->AddLine(D2D1::Point2F(pBR.x + ox, pBR.y + oy));
            sink->AddLine(D2D1::Point2F(pBL.x + ox, pBL.y + oy));
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            sink->Close();
        }
        return geo;
    };

    // 1. 直接投射在桌面壁纸上的柔和透视阴影
    for (int sIdx = 3; sIdx >= 1; --sIdx) {
        auto shGeo = buildQuadGeo(sIdx * 2.2f, sIdx * 3.0f);
        winrt::com_ptr<ID2D1SolidColorBrush> shB;
        ctx->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 0.11f * alpha * (4 - sIdx)), shB.put());
        if (shGeo && shB) ctx->FillGeometry(shGeo.get(), shB.get());
    }

    auto cardGeo = buildQuadGeo(0.0f, 0.0f);
    if (!cardGeo) return;

    // 2. 卡片底色 + 36 列垂直透视切片渲染真实窗口内容（完美适配任意 GPU，零锯齿）
    winrt::com_ptr<ID2D1SolidColorBrush> plateB;
    ctx->CreateSolidColorBrush(D2D1::ColorF(0.95f, 0.96f, 0.98f, 0.96f * alpha), plateB.put());
    ctx->FillGeometry(cardGeo.get(), plateB.get());

    if (!snap.Empty()) {
        const auto props = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
        winrt::com_ptr<ID2D1Bitmap1> bmp;
        if (SUCCEEDED(ctx->CreateBitmap(
                D2D1::SizeU(static_cast<UINT32>(snap.width), static_cast<UINT32>(snap.height)),
                snap.bgra.data(), static_cast<UINT32>(snap.width) * 4, props, bmp.put())) &&
            bmp) {
            winrt::com_ptr<ID2D1Layer> layer;
            ctx->CreateLayer(nullptr, layer.put());
            if (layer) {
                ctx->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), cardGeo.get()), layer.get());
                constexpr int kCols = 24;
                const float bw = static_cast<float>(snap.width);
                const float bh = static_cast<float>(snap.height);
                for (int c = 0; c < kCols; ++c) {
                    const float u0 = static_cast<float>(c) / kCols;
                    const float u1 = static_cast<float>(c + 1) / kCols;
                    const float um = (u0 + u1) * 0.5f;
                    const float topY = mathx::Lerp(pTL.y, pTR.y, um);
                    const float botY = mathx::Lerp(pBL.y, pBR.y, um);
                    const D2D1_RECT_F dst =
                        D2D1::RectF(x + u0 * w, topY, x + u1 * w + 0.8f, botY);
                    const D2D1_RECT_F src = D2D1::RectF(u0 * bw, 0.0f, u1 * bw, bh);
                    ctx->DrawBitmap(bmp.get(), &dst, alpha, D2D1_INTERPOLATION_MODE_LINEAR, &src);
                }
                ctx->PopLayer();
            }
        }
    } else if (tipFmt && !fallbackTitle.empty()) {
        winrt::com_ptr<ID2D1SolidColorBrush> txtB;
        ctx->CreateSolidColorBrush(D2D1::ColorF(0.22f, 0.25f, 0.32f, 0.85f * alpha), txtB.put());
        ctx->DrawTextW(fallbackTitle.c_str(), static_cast<UINT32>(fallbackTitle.size()), tipFmt,
                       D2D1::RectF(x + 10.0f, y + h * 0.32f, x + w - 10.0f, y + h * 0.68f), txtB.get());
    }

    // 3. iOS 26 液态玻璃菲涅耳折射高光边（悬停时柔和蓝白辉光）
    const D2D1_GRADIENT_STOP rimStops[3] = {
        {0.0f, hovered ? D2D1::ColorF(0.45f, 0.82f, 1.0f, 0.98f)
                       : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.72f * alpha)},
        {0.55f, hovered ? D2D1::ColorF(0.16f, 0.58f, 1.0f, 0.76f)
                        : D2D1::ColorF(0.88f, 0.94f, 1.0f, 0.24f * alpha)},
        {1.0f, hovered ? D2D1::ColorF(0.60f, 0.88f, 1.0f, 0.94f)
                       : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.52f * alpha)},
    };
    winrt::com_ptr<ID2D1GradientStopCollection> rCol;
    winrt::com_ptr<ID2D1LinearGradientBrush> rimB;
    if (SUCCEEDED(ctx->CreateGradientStopCollection(rimStops, 3, rCol.put())) &&
        SUCCEEDED(ctx->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(pTL, pBR), rCol.get(), rimB.put()))) {
        ctx->DrawGeometry(cardGeo.get(), rimB.get(), hovered ? 2.1f : 1.15f);
    }
}

constexpr UINT_PTR kDragHoverTimerId = 4101;
constexpr UINT_PTR kDragFinishTimerId = 4102;
constexpr UINT kDragHoverTickMs = 30;
constexpr UINT kDragFinishTickMs = 80;
constexpr ULONGLONG kDragPostDropSettleMs = 260;

bool IsAnyDragMouseButtonDown() {
    return ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) ||
           ((GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0);
}

// 轻量 OLE IDropTarget：接收任意拖放对象（文件/图片/文本/虚拟文件等）的悬停坐标，
// 始终返回 DROPEFFECT_NONE，绝不吞掉或误删源文件，仅用于触发台前调度唤出与自动切窗。
class StageHoverDropTarget final : public IDropTarget {
public:
    struct Callbacks {
        std::function<void(POINT screenPt)> onDragOver;
        std::function<void()> onDragLeave;
        std::function<void()> onDrop;
    };

    explicit StageHoverDropTarget(Callbacks cbs) : m_cbs(std::move(cbs)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (!ppvObject) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDropTarget) {
            *ppvObject = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }
        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&m_refCount));
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const LONG count = InterlockedDecrement(&m_refCount);
        if (count == 0) delete this;
        return static_cast<ULONG>(count);
    }

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject*, DWORD, POINTL pt, DWORD* pdwEffect) override {
        if (m_cbs.onDragOver) m_cbs.onDragOver(POINT{pt.x, pt.y});
        if (pdwEffect) *pdwEffect = DROPEFFECT_NONE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL pt, DWORD* pdwEffect) override {
        if (m_cbs.onDragOver) m_cbs.onDragOver(POINT{pt.x, pt.y});
        if (pdwEffect) *pdwEffect = DROPEFFECT_NONE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragLeave() override {
        if (m_cbs.onDragLeave) m_cbs.onDragLeave();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Drop(IDataObject*, DWORD, POINTL, DWORD* pdwEffect) override {
        if (m_cbs.onDrop) m_cbs.onDrop();
        if (pdwEffect) *pdwEffect = DROPEFFECT_NONE;
        return S_OK;
    }

private:
    LONG m_refCount = 1;
    Callbacks m_cbs;
};

}  // namespace

StageManager::~StageManager() {
    ResetDragState(true);
    RevokeDragDropTargets();
    RestoreAllManagedWindows();
    if (m_triggerHwnd) DestroyWindow(m_triggerHwnd);
    if (m_stripHwnd) DestroyWindow(m_stripHwnd);
}

void StageManager::EmergencyRestoreWindows() {
    std::vector<HWND> toRestore;
    {
        std::lock_guard<std::mutex> lock(g_stageMutex);
        toRestore.swap(g_stageHiddenHwnds);
    }
    for (HWND h : toRestore) {
        if (h && IsWindow(h) && IsIconic(h)) {
            ShowWindowAsync(h, SW_RESTORE);
        }
    }
}

void StageManager::Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx) {
    m_host = &host;
    m_gfx = &gfx;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_HAND);
    wc.lpfnWndProc = &StageManager::StripWndProc;
    wc.lpszClassName = kStageStripClass;
    RegisterClassExW(&wc);

    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = &StageManager::TriggerWndProc;
    wc.lpszClassName = kStageTriggerClass;
    RegisterClassExW(&wc);

    m_stripHwnd = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
        kStageStripClass, L"MacDockStageManager", WS_POPUP, 0, 0, 190, 560, nullptr, nullptr, hInst, this);
    m_triggerHwnd = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
        kStageTriggerClass, L"MacDockStageTrigger", WS_POPUP, 0, 0, 5, 420, nullptr, nullptr, hInst, this);

    if (m_stripHwnd) {
        const auto& c = host.GetCompositor();
        m_target = host.CreateWindowTarget(m_stripHwnd, true);
        m_root = c.CreateContainerVisual();
        m_root.RelativeSizeAdjustment({1.0f, 1.0f});
        m_canvas = c.CreateSpriteVisual();
        m_canvas.RelativeSizeAdjustment({1.0f, 1.0f});
        m_root.Children().InsertAtTop(m_canvas);
        m_target.Root(m_root);
    }
    RegisterDragDropTargets();
}

void StageManager::Configure(bool enabled, bool autoHide, int maxGroups, HMONITOR monitor, float dpiScale,
                             const Theme& theme, bool menuBarVisible, bool useMacIcons) {
    const bool wasEnabled = m_enabled;
    m_enabled = enabled;
    m_autoHide = autoHide;
    m_useMacIcons = useMacIcons;
    m_maxGroups = std::clamp(maxGroups, 3, 6);
    m_monitor = monitor;
    m_dpiScale = std::max(1.0f, dpiScale);
    m_theme = theme;
    m_menuBarVisible = menuBarVisible;

    if (!m_enabled) {
        ResetDragState(true);
        if (wasEnabled) RestoreAllManagedWindows();
        m_surface = nullptr;
        if (m_canvas) m_canvas.Brush(nullptr);
        if (m_stripHwnd) ShowWindow(m_stripHwnd, SW_HIDE);
        if (m_triggerHwnd) ShowWindow(m_triggerHwnd, SW_HIDE);
        return;
    }

    if (!wasEnabled) {
        m_stripHiddenByAutoHide = false;
        m_pointerOverStrip = false;
        m_lastCaptureMs = 0;
        if (!m_apps.empty()) {
            std::vector<std::wstring> keys;
            std::wstring fgKey;
            for (const auto& a : m_apps) {
                keys.push_back(a.key);
                if (a.HasForeground()) fgKey = a.key;
            }
            m_logic.SyncRunningKeys(keys, fgKey);
            CaptureLiveStageSnapshots();
            ApplyStageVisibility();
        }
    }
    RebuildCards(true);
    if (!wasEnabled) NudgeActiveStageWindowsAwayFromStrip();
    CheckAutoHide();
}

void StageManager::ApplyTheme(const Theme& theme) {
    m_theme = theme;
    if (m_enabled && m_stripHwnd && !m_cards.empty()) Redraw();
}

bool StageManager::WasRecentlyMinimizedByStage(HWND hwnd) const {
    if (!hwnd) return false;
    auto it = m_recentlyMinimizedByStageMs.find(hwnd);
    if (it == m_recentlyMinimizedByStageMs.end()) return false;
    return (GetTickCount64() - it->second) < 1400;
}

void StageManager::RestoreAllManagedWindows() {
    ResetDragState(true);
    for (HWND h : m_minimizedByUs) {
        if (h && IsWindow(h) && IsIconic(h)) {
            ShowWindowAsync(h, SW_RESTORE);
        }
    }
    m_minimizedByUs.clear();
    m_recentlyMinimizedByStageMs.clear();
    m_activationGraceUntilMs = 0;
    m_pendingActiveKey.clear();
    SyncGlobalHiddenSet(m_minimizedByUs);
}

void StageManager::CaptureLiveStageSnapshots() {
    if (!m_enabled) return;
    // 台前调度条自动隐藏时跳过周期性截图；窗口被收拢前 ApplyStageVisibility 仍会补采首帧缩略图
    if (m_stripHiddenByAutoHide && !m_pointerOverStrip) return;

    const ULONGLONG now = GetTickCount64();
    const bool allowBatchRefresh = (now - m_lastCaptureMs >= 3000);
    if (allowBatchRefresh) m_lastCaptureMs = now;

    bool updated = false;
    for (const auto& app : m_apps) {
        for (const auto& w : app.windows) {
            if (!w.hwnd || !IsWindow(w.hwnd) || IsIconic(w.hwnd) || !IsWindowVisible(w.hwnd)) continue;
            const bool missing = (m_liveWindowSnapshots.find(w.hwnd) == m_liveWindowSnapshots.end());
            if (!missing && !allowBatchRefresh) continue;
            if (!missing && !w.foreground) continue;
            // 仅对首次缺少缩略图的非前台窗口使用 PrintWindow，避免常规更新卡死主线程
            IconBitmap cap = CaptureWindowThumb(w.hwnd, missing);
            if (!cap.Empty()) {
                m_liveWindowSnapshots[w.hwnd] = std::move(cap);
                updated = true;
            }
        }
    }
    for (auto it = m_liveWindowSnapshots.begin(); it != m_liveWindowSnapshots.end();) {
        if (!IsWindow(it->first)) {
            it = m_liveWindowSnapshots.erase(it);
            updated = true;
        } else {
            ++it;
        }
    }
    if (updated) ++m_snapshotRevision;
}

void StageManager::NudgeActiveStageWindowsAwayFromStrip() {
    if (!m_enabled || m_cards.empty() || m_stripHiddenByAutoHide) return;
    // 用户正在拖动窗口时绝不抢夺窗口位置！
    if ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) return;

    HMONITOR mon = m_monitor ? m_monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return;

    const int safeLeft = mi.rcWork.left + static_cast<int>(std::lround(174.0f * m_dpiScale));
    const int maxStageW = std::max(480, static_cast<int>(mi.rcWork.right - safeLeft - 14 * m_dpiScale));

    for (const auto& app : m_apps) {
        if (!m_logic.IsActive(app.key)) continue;
        for (const auto& w : app.windows) {
            if (!w.hwnd || !IsWindow(w.hwnd) || IsIconic(w.hwnd) || IsZoomed(w.hwnd)) continue;
            RECT wr{};
            if (!GetWindowRect(w.hwnd, &wr)) continue;
            if (wr.left < safeLeft && wr.left >= mi.rcMonitor.left - 16) {
                const int curW = std::min(static_cast<int>(wr.right - wr.left), maxStageW);
                const int curH = wr.bottom - wr.top;
                SetWindowPos(w.hwnd, nullptr, safeLeft, wr.top, curW, curH,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
        }
    }
}

void StageManager::UpdateApps(const std::vector<TrackedApp>& apps) {
    m_apps = apps;
    if (!m_enabled) {
        // 台前调度关闭时只同步轻量逻辑键，绝不截图或干预任何窗口！
        std::vector<std::wstring> keys;
        keys.reserve(apps.size());
        std::wstring fgKey;
        for (const auto& a : apps) {
            keys.push_back(a.key);
            if (a.HasForeground()) fgKey = a.key;
        }
        m_logic.SyncRunningKeys(keys, fgKey);
        return;
    }

    CaptureLiveStageSnapshots();

    std::vector<std::wstring> keys;
    keys.reserve(apps.size());
    std::wstring fgKey;
    for (const auto& a : apps) {
        keys.push_back(a.key);
        if (a.HasForeground()) fgKey = a.key;
    }

    // 关键 Bug 修复：用户刚点击台前调度卡片切换舞台后的 900ms 宽限期内（或外部拖放切换进行中），
    // 锁定目标为活跃舞台，防止旧窗口的焦点残留或 DoDragDrop 源窗口把刚切出来的窗口反杀回去！
    const ULONGLONG now = GetTickCount64();
    if (m_dragDeferMinimize && !m_pendingActiveKey.empty()) {
        fgKey = m_pendingActiveKey;
    } else if (now < m_activationGraceUntilMs && !m_pendingActiveKey.empty()) {
        if (fgKey == m_pendingActiveKey) {
            // 新舞台已成功获得前台焦点，可提前结束宽限
            m_activationGraceUntilMs = 0;
        } else {
            fgKey = m_pendingActiveKey;
        }
    }

    m_logic.SyncRunningKeys(keys, fgKey);
    ApplyStageVisibility();
    RebuildCards();
    CheckAutoHide();
}

void StageManager::ActivateAppGroup(const std::wstring& appKey, bool addToStage) {
    if (appKey.empty()) return;
    auto it = std::find_if(m_apps.begin(), m_apps.end(),
                           [&](const TrackedApp& a) { return a.key == appKey; });
    if (it == m_apps.end()) return;

    if (m_enabled) {
        // 进入切换宽限期，锁定目标舞台不被异步焦点事件反杀
        m_pendingActiveKey = appKey;
        m_activationGraceUntilMs = GetTickCount64() + 900;
        m_logic.ActivateGroup(appKey, addToStage);
    }

    // 先恢复并置顶新舞台窗口，再最小化后台窗口（杜绝画面闪退到桌面！）
    for (const auto& w : it->windows) {
        if (w.hwnd && IsWindow(w.hwnd)) {
            m_minimizedByUs.erase(w.hwnd);
            Launcher::ActivateWindow(w.hwnd);
        }
    }

    if (m_enabled) {
        ApplyStageVisibility();
        RebuildCards();
        NudgeActiveStageWindowsAwayFromStrip();
        CheckAutoHide();
    }
}

void StageManager::ApplyStageVisibility() {
    if (!m_enabled || m_apps.size() <= 1) return;

    const ULONGLONG now = GetTickCount64();

    // Pass 1：先恢复所有活跃舞台窗口
    for (const auto& app : m_apps) {
        if (!m_logic.IsActive(app.key)) continue;
        for (const auto& w : app.windows) {
            if (!w.hwnd || !IsWindow(w.hwnd)) continue;
            if (m_minimizedByUs.erase(w.hwnd) > 0 && IsIconic(w.hwnd)) {
                ShowWindowAsync(w.hwnd, SW_RESTORE);
            }
        }
    }

    // Pass 2：再将非活跃舞台的窗口收拢至左侧（同时标记给 Genie 跳过吸入动效）
    // 外部文件拖放切窗期间暂停收拢，防止最小化正在执行 DoDragDrop 的源窗口导致拖放中断！
    if (!m_dragDeferMinimize) {
        for (const auto& app : m_apps) {
            if (m_logic.IsActive(app.key)) continue;
            for (const auto& w : app.windows) {
                if (!w.hwnd || !IsWindow(w.hwnd)) continue;
                if (!IsIconic(w.hwnd) && IsWindowVisible(w.hwnd)) {
                    if (m_liveWindowSnapshots.find(w.hwnd) == m_liveWindowSnapshots.end()) {
                        IconBitmap cap = CaptureWindowThumb(w.hwnd, true);
                        if (!cap.Empty()) {
                            m_liveWindowSnapshots[w.hwnd] = std::move(cap);
                            ++m_snapshotRevision;
                        }
                    }
                    m_recentlyMinimizedByStageMs[w.hwnd] = now;
                    ShowWindowAsync(w.hwnd, SW_MINIMIZE);
                    m_minimizedByUs.insert(w.hwnd);
                }
            }
        }
    }

    for (auto it = m_minimizedByUs.begin(); it != m_minimizedByUs.end();) {
        if (!*it || !IsWindow(*it)) it = m_minimizedByUs.erase(it);
        else ++it;
    }
    for (auto it = m_recentlyMinimizedByStageMs.begin(); it != m_recentlyMinimizedByStageMs.end();) {
        if (!IsWindow(it->first) || now - it->second > 4000) it = m_recentlyMinimizedByStageMs.erase(it);
        else ++it;
    }
    SyncGlobalHiddenSet(m_minimizedByUs);
}

void StageManager::RebuildCards(bool force) {
    if (!m_enabled || !m_stripHwnd || !m_host || !m_gfx) {
        m_cards.clear();
        m_hoverIndex = -1;
        m_lastCardsSig.clear();
        return;
    }

    const auto inactiveKeys = m_logic.InactiveGroups(m_maxGroups);
    if (inactiveKeys.empty()) {
        m_cards.clear();
        m_hoverIndex = -1;
        m_lastCardsSig.clear();
        if (IsWindowVisible(m_stripHwnd)) ShowWindow(m_stripHwnd, SW_HIDE);
        if (m_triggerHwnd && IsWindowVisible(m_triggerHwnd)) ShowWindow(m_triggerHwnd, SW_HIDE);
        return;
    }

    std::wstring sig;
    sig.reserve(256);
    sig += std::to_wstring(m_snapshotRevision);
    sig.push_back(L'|');
    sig += std::to_wstring(static_cast<int>(std::lround(m_dpiScale * 100.0f)));
    sig.push_back(L'|');
    sig.push_back(m_menuBarVisible ? L'1' : L'0');
    sig.push_back(m_useMacIcons ? L'1' : L'0');
    for (const auto& key : inactiveKeys) {
        auto it = std::find_if(m_apps.begin(), m_apps.end(),
                               [&](const TrackedApp& a) { return a.key == key; });
        if (it == m_apps.end() || it->windows.empty()) continue;
        sig.push_back(L'#');
        sig += it->key;
        for (const auto& w : it->windows) {
            if (w.hwnd && IsWindow(w.hwnd)) {
                sig.push_back(L',');
                sig += std::to_wstring(reinterpret_cast<uintptr_t>(w.hwnd));
            }
        }
    }
    if (!force && sig == m_lastCardsSig && !m_cards.empty()) {
        return;
    }
    m_lastCardsSig = std::move(sig);
    m_cards.clear();
    m_hoverIndex = -1;

    constexpr float kLeftPad = 18.0f;
    constexpr float kTopPad = 10.0f;
    constexpr float kCardW = 142.0f;
    constexpr float kCardH = 104.0f;
    constexpr float kCardGap = 20.0f;

    const int iconPx = std::clamp(static_cast<int>(std::lround(44.0f * m_dpiScale)), 48, 128);
    float curY = kTopPad;
    for (const auto& key : inactiveKeys) {
        auto it = std::find_if(m_apps.begin(), m_apps.end(),
                               [&](const TrackedApp& a) { return a.key == key; });
        if (it == m_apps.end() || it->windows.empty()) continue;

        GroupCard card;
        card.appKey = it->key;
        card.appName = it->displayName;
        card.exePath = it->exePath;
        card.aumid = it->aumid;
        for (const auto& w : it->windows) {
            if (w.hwnd && IsWindow(w.hwnd)) card.hwnds.push_back(w.hwnd);
        }
        if (card.hwnds.empty()) continue;

        if (auto sIt = m_liveWindowSnapshots.find(card.hwnds[0]); sIt != m_liveWindowSnapshots.end()) {
            card.windowSnap = sIt->second;
        }
        if (card.hwnds.size() > 1) {
            if (auto bIt = m_liveWindowSnapshots.find(card.hwnds[1]); bIt != m_liveWindowSnapshots.end()) {
                card.backWindowSnap = bIt->second;
            }
        }

        auto icIt = m_iconCache.find(it->key);
        if (icIt == m_iconCache.end()) {
            const std::wstring target =
                !it->aumid.empty() ? (L"shell:AppsFolder\\" + it->aumid) : it->exePath;
            IconBitmap ico;
            if (m_useMacIcons) {
                ico = MacAppIcons::TryRenderForTarget(target, it->displayName, iconPx);
            }
            if (ico.Empty()) {
                ico = IconExtractor::ExtractForWindow(card.hwnds[0], it->exePath, it->aumid, iconPx);
            }
            icIt = m_iconCache.emplace(it->key, std::move(ico)).first;
        }
        card.appIcon = icIt->second;

        card.xDip = kLeftPad;
        card.yDip = curY;
        card.wDip = kCardW;
        card.hDip = kCardH;
        curY += kCardH + kCardGap;
        m_cards.push_back(std::move(card));
    }

    if (m_cards.empty()) {
        ShowWindow(m_stripHwnd, SW_HIDE);
        return;
    }

    const float totalW = kCardW + kLeftPad + 22.0f;
    const float totalH = curY - kCardGap + 22.0f;
    m_winW = std::max(120, static_cast<int>(std::ceil(totalW * m_dpiScale)));
    m_winH = std::max(120, static_cast<int>(std::ceil(totalH * m_dpiScale)));

    if (!m_surface) {
        m_surface = m_host->CreateDrawingSurface(m_winW, m_winH);
        auto sb = m_host->GetCompositor().CreateSurfaceBrush(m_surface);
        sb.Stretch(wuc::CompositionStretch::Fill);
        m_canvas.Brush(sb);
    } else {
        m_surface.Resize({m_winW, m_winH});
    }

    if (m_gfx->DWriteFactory() &&
        (!m_badgeFmt || !m_tipFmt || std::fabs(m_fmtDpiScale - m_dpiScale) > 0.01f)) {
        m_fmtDpiScale = m_dpiScale;
        m_badgeFmt = nullptr;
        m_tipFmt = nullptr;
        m_gfx->DWriteFactory()->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_BOLD,
                                                 DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                 10.0f * m_dpiScale, L"zh-CN", m_badgeFmt.put());
        if (m_badgeFmt) {
            m_badgeFmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            m_badgeFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
        m_gfx->DWriteFactory()->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                                 DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                 11.0f * m_dpiScale, L"zh-CN", m_tipFmt.put());
        if (m_tipFmt) {
            m_tipFmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            m_tipFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
    }

    Redraw();
    UpdateStripPlacement();
}

void StageManager::CheckAutoHide() {
    if (!m_enabled || !m_stripHwnd || m_cards.empty()) return;

    // 实时校验鼠标是否仍在左侧台前调度条区域内，避免触边唤出后悬停标志卡死
    if (m_pointerOverStrip && IsWindowVisible(m_stripHwnd)) {
        POINT curPt{};
        RECT stripRc{};
        if (GetCursorPos(&curPt) && GetWindowRect(m_stripHwnd, &stripRc)) {
            if (curPt.x > stripRc.right + static_cast<int>(18.0f * m_dpiScale) ||
                curPt.y < stripRc.top - 18 || curPt.y > stripRc.bottom + 18) {
                m_pointerOverStrip = false;
            }
        }
    }

    bool shouldHide = false;
    if (m_autoHide && !m_pointerOverStrip) {
        HMONITOR mon = m_monitor ? m_monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(mon, &mi)) {
            const int leftZone = mi.rcWork.left + static_cast<int>(std::ceil(162.0f * m_dpiScale));
            for (const auto& app : m_apps) {
                if (!m_logic.IsActive(app.key)) continue;
                for (const auto& w : app.windows) {
                    if (!w.hwnd || !IsWindow(w.hwnd) || IsIconic(w.hwnd) || !IsWindowVisible(w.hwnd)) continue;
                    if (IsZoomed(w.hwnd)) {
                        shouldHide = true;
                        break;
                    }
                    RECT wr{};
                    if (GetWindowRect(w.hwnd, &wr) && wr.left < leftZone) {
                        shouldHide = true;
                        break;
                    }
                }
                if (shouldHide) break;
            }
        }
    }

    if (shouldHide != m_stripHiddenByAutoHide) {
        m_stripHiddenByAutoHide = shouldHide;
        UpdateStripPlacement();
    }
}

void StageManager::UpdateStripPlacement() {
    if (!m_stripHwnd || !m_enabled || m_cards.empty()) return;

    HMONITOR mon = m_monitor ? m_monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);

    const int topOffset = static_cast<int>(std::lround((m_menuBarVisible ? 36.0f : 14.0f) * m_dpiScale));
    const int availH = (mi.rcMonitor.bottom - mi.rcMonitor.top) - topOffset - static_cast<int>(82.0f * m_dpiScale);
    const int stripY = mi.rcMonitor.top + topOffset + std::max(0, (availH - m_winH) / 2);
    const int stripX = mi.rcMonitor.left;
    const int triggerW = std::max(5, static_cast<int>(std::lround(6.0f * m_dpiScale)));

    if (m_stripHiddenByAutoHide) {
        ShowWindow(m_stripHwnd, SW_HIDE);
        if (m_triggerHwnd) {
            const int triggerY = mi.rcMonitor.top + topOffset;
            const int triggerH = std::max(std::max(180, m_winH), availH);
            SetWindowPos(m_triggerHwnd, HWND_TOPMOST, mi.rcMonitor.left, triggerY, triggerW,
                         triggerH, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }
    } else {
        if (m_triggerHwnd) ShowWindow(m_triggerHwnd, SW_HIDE);
        SetWindowPos(m_stripHwnd, HWND_TOPMOST, stripX, stripY, m_winW, m_winH,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
}

void StageManager::Redraw() {
    if (!m_host || !m_surface) return;
    const float s = m_dpiScale;

    m_host->Draw(m_surface, m_winW, m_winH, [&](ID2D1DeviceContext* ctx) {
        ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

        winrt::com_ptr<ID2D1SolidColorBrush> badgeBg, whiteB, iconShadowB;
        ctx->CreateSolidColorBrush(D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.96f), badgeBg.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.98f), whiteB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 0.34f), iconShadowB.put());

        const auto bmpProps = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));

        for (size_t i = 0; i < m_cards.size(); ++i) {
            const auto& c = m_cards[i];
            const bool hov = (static_cast<int>(i) == m_hoverIndex);
            const float liftX = hov ? 5.0f * s : 0.0f;
            const float x = (c.xDip + 6.0f) * s + liftX;
            const float y = c.yDip * s;
            const float w = (c.wDip - 10.0f) * s;
            const float h = (c.hDip - 8.0f) * s;

            // 多窗口组：先绘制后层错位侧倾窗口（形成 macOS 叠放景深）
            if (c.hwnds.size() > 1) {
                DrawTiltedWindowQuad(ctx, c.backWindowSnap.Empty() ? c.windowSnap : c.backWindowSnap,
                                     x + 9.0f * s, y - 6.0f * s, w * 0.92f, h * 0.92f, 0.11f, 0.78f, false,
                                     L"", nullptr);
            }

            // 前层主侧倾窗口（左侧高、右侧内收透视）
            DrawTiltedWindowQuad(ctx, c.windowSnap, x, y, w, h, 0.11f, 1.0f, hov, c.appName, m_tipFmt.get());

            // 左下角标志性叠放圆角应用图标徽章（与 macOS 台前调度实拍图 1:1 对齐！）
            const float icoSz = (hov ? 36.0f : 33.0f) * s;
            const float icoX = x - 8.0f * s;
            const float icoY = y + h - icoSz + 6.0f * s;
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(
                    D2D1::RectF(icoX + 1.5f * s, icoY + 2.5f * s, icoX + icoSz + 1.5f * s,
                                icoY + icoSz + 2.5f * s),
                    8.0f * s, 8.0f * s),
                iconShadowB.get());

            if (!c.appIcon.Empty()) {
                winrt::com_ptr<ID2D1Bitmap1> ibmp;
                if (SUCCEEDED(ctx->CreateBitmap(
                        D2D1::SizeU(static_cast<UINT32>(c.appIcon.width),
                                    static_cast<UINT32>(c.appIcon.height)),
                        c.appIcon.bgra.data(), static_cast<UINT32>(c.appIcon.width) * 4, bmpProps,
                        ibmp.put())) &&
                    ibmp) {
                    const D2D1_RECT_F dst = D2D1::RectF(icoX, icoY, icoX + icoSz, icoY + icoSz);
                    ctx->DrawBitmap(ibmp.get(), &dst, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                }
            }

            // 多窗口数量角标
            if (c.hwnds.size() > 1 && m_badgeFmt) {
                const float bx = x + w - 4.0f * s;
                const float by = y + 10.0f * s;
                const float br = 8.5f * s;
                ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(bx, by), br, br), badgeBg.get());
                const std::wstring cnt = std::to_wstring(c.hwnds.size());
                ctx->DrawTextW(cnt.c_str(), static_cast<UINT32>(cnt.size()), m_badgeFmt.get(),
                               D2D1::RectF(bx - br, by - br, bx + br, by + br), whiteB.get());
            }

            // 拖放文件悬停蓄力切换进度条（避开左下角图标徽章，视觉反馈即将切入该窗口）
            if (m_dragOverStrip && hov && m_dragHoverProgress > 0.01f) {
                const float prog = std::clamp(m_dragHoverProgress, 0.0f, 1.0f);
                const float barH = 4.5f * s;
                const float barL = x + 32.0f * s;
                const float barR = x + w - 12.0f * s;
                const float barT = y + h - 13.0f * s;
                const float barB = barT + barH;
                if (barR > barL + 12.0f * s) {
                    const float radius = barH * 0.5f;
                    winrt::com_ptr<ID2D1SolidColorBrush> trackB, fillB;
                    ctx->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.36f), trackB.put());
                    ctx->CreateSolidColorBrush(D2D1::ColorF(0.16f, 0.66f, 1.0f, 0.98f), fillB.put());
                    if (trackB) {
                        ctx->FillRoundedRectangle(
                            D2D1::RoundedRect(D2D1::RectF(barL, barT, barR, barB), radius, radius),
                            trackB.get());
                    }
                    const float fillR = barL + std::max(barH, (barR - barL) * prog);
                    if (fillB) {
                        ctx->FillRoundedRectangle(
                            D2D1::RoundedRect(D2D1::RectF(barL, barT, std::min(barR, fillR), barB),
                                              radius, radius),
                            fillB.get());
                    }
                }
            }
        }
    });
}

int StageManager::HitTestCard(float lx, float ly) const {
    for (size_t i = 0; i < m_cards.size(); ++i) {
        const auto& c = m_cards[i];
        if (lx >= 0.0f && lx <= c.xDip + c.wDip + 8.0f && ly >= c.yDip - 4.0f &&
            ly <= c.yDip + c.hDip + 8.0f) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

LRESULT CALLBACK StageManager::StripWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    StageManager* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<StageManager*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<StageManager*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleStripMessage(hwnd, msg, wParam, lParam)
                : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK StageManager::TriggerWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    StageManager* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<StageManager*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<StageManager*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleTriggerMessage(hwnd, msg, wParam, lParam)
                : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT StageManager::HandleTriggerMessage(HWND, UINT msg, WPARAM, LPARAM) {
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (msg == WM_MOUSEMOVE && m_stripHiddenByAutoHide) {
        m_pointerOverStrip = true;
        m_stripHiddenByAutoHide = false;
        CaptureLiveStageSnapshots();
        RebuildCards(false);
        UpdateStripPlacement();
        return 0;
    }
    return 0;
}

LRESULT StageManager::HandleStripMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_MOUSEMOVE: {
            if (!m_pointerOverStrip) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                m_pointerOverStrip = true;
            }
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale;
            const int hit = HitTestCard(lx, ly);
            if (hit != m_hoverIndex) {
                m_hoverIndex = hit;
                Redraw();
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            m_pointerOverStrip = false;
            if (m_hoverIndex != -1) {
                m_hoverIndex = -1;
                Redraw();
            }
            CheckAutoHide();
            return 0;

        case WM_LBUTTONUP: {
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale;
            const int hit = HitTestCard(lx, ly);
            if (hit >= 0 && static_cast<size_t>(hit) < m_cards.size()) {
                const bool shiftHeld = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                ActivateAppGroup(m_cards[hit].appKey, shiftHeld);
            }
            return 0;
        }

        case WM_TIMER:
            if (wParam == kDragHoverTimerId) {
                OnDragHoverTimer();
                return 0;
            }
            if (wParam == kDragFinishTimerId) {
                OnDragFinishTimer();
                return 0;
            }
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void StageManager::RegisterDragDropTargets() {
    if (m_stripHwnd && !m_stripDropTarget) {
        StageHoverDropTarget::Callbacks cbs;
        cbs.onDragOver = [this](POINT pt) { HandleStripDragOver(pt); };
        cbs.onDragLeave = [this]() { HandleStripDragLeave(); };
        cbs.onDrop = [this]() { HandleStripDragLeave(); };
        m_stripDropTarget = new StageHoverDropTarget(std::move(cbs));
        const HRESULT hr = RegisterDragDrop(m_stripHwnd, m_stripDropTarget);
        if (FAILED(hr)) {
            LOG(L"StageManager: RegisterDragDrop(strip) failed (0x%08X)", static_cast<unsigned>(hr));
            m_stripDropTarget->Release();
            m_stripDropTarget = nullptr;
        }
    }
    if (m_triggerHwnd && !m_triggerDropTarget) {
        StageHoverDropTarget::Callbacks cbs;
        cbs.onDragOver = [this](POINT pt) { HandleTriggerDragOver(pt); };
        // 触发条唤出台前调度条后会立即隐藏并收到 DragLeave，此时不应再把台前调度条收起
        m_triggerDropTarget = new StageHoverDropTarget(std::move(cbs));
        const HRESULT hr = RegisterDragDrop(m_triggerHwnd, m_triggerDropTarget);
        if (FAILED(hr)) {
            LOG(L"StageManager: RegisterDragDrop(trigger) failed (0x%08X)", static_cast<unsigned>(hr));
            m_triggerDropTarget->Release();
            m_triggerDropTarget = nullptr;
        }
    }
}

void StageManager::RevokeDragDropTargets() {
    if (m_triggerDropTarget) {
        if (m_triggerHwnd) RevokeDragDrop(m_triggerHwnd);
        m_triggerDropTarget->Release();
        m_triggerDropTarget = nullptr;
    }
    if (m_stripDropTarget) {
        if (m_stripHwnd) RevokeDragDrop(m_stripHwnd);
        m_stripDropTarget->Release();
        m_stripDropTarget = nullptr;
    }
}

void StageManager::EnsureDragHoverTimer(bool active) {
    if (!m_stripHwnd) {
        m_dragHoverTimerActive = false;
        return;
    }
    if (active && !m_dragHoverTimerActive) {
        if (SetTimer(m_stripHwnd, kDragHoverTimerId, kDragHoverTickMs, nullptr) != 0) {
            m_dragHoverTimerActive = true;
        }
    } else if (!active && m_dragHoverTimerActive) {
        KillTimer(m_stripHwnd, kDragHoverTimerId);
        m_dragHoverTimerActive = false;
    }
}

void StageManager::EnsureDragFinishTimer(bool active) {
    if (!m_stripHwnd) {
        m_dragFinishTimerActive = false;
        return;
    }
    if (active && !m_dragFinishTimerActive) {
        if (SetTimer(m_stripHwnd, kDragFinishTimerId, kDragFinishTickMs, nullptr) != 0) {
            m_dragFinishTimerActive = true;
        }
    } else if (!active && m_dragFinishTimerActive) {
        KillTimer(m_stripHwnd, kDragFinishTimerId);
        m_dragFinishTimerActive = false;
    }
}

void StageManager::ResetDragState(bool clearDeferredMinimize) {
    EnsureDragHoverTimer(false);
    m_dragOverStrip = false;
    m_dragHoverProgress = 0.0f;
    m_dragHover.Reset();
    if (clearDeferredMinimize) {
        EnsureDragFinishTimer(false);
        m_dragDeferMinimize = false;
        m_dragReleaseTimeMs = 0;
    }
}

void StageManager::HandleTriggerDragOver(POINT screenPt) {
    if (!m_enabled || m_cards.empty()) return;
    if (m_stripHiddenByAutoHide) {
        m_pointerOverStrip = true;
        m_stripHiddenByAutoHide = false;
        CaptureLiveStageSnapshots();
        RebuildCards(false);
        UpdateStripPlacement();
    }
    HandleStripDragOver(screenPt);
}

void StageManager::HandleStripDragOver(POINT screenPt) {
    if (!m_enabled || !m_stripHwnd || m_cards.empty()) return;
    m_dragOverStrip = true;
    m_pointerOverStrip = true;

    POINT clientPt = screenPt;
    if (!ScreenToClient(m_stripHwnd, &clientPt)) return;
    const float lx = static_cast<float>(clientPt.x) / m_dpiScale;
    const float ly = static_cast<float>(clientPt.y) / m_dpiScale;
    StepDragHoverAt(HitTestCard(lx, ly), screenPt);
}

void StageManager::HandleStripDragLeave() {
    const bool hadVisual = (m_hoverIndex != -1 || m_dragHoverProgress > 0.0f);
    ResetDragState(false);
    m_pointerOverStrip = false;
    m_hoverIndex = -1;
    if (hadVisual && m_enabled && m_stripHwnd && !m_cards.empty()) {
        Redraw();
    }
    CheckAutoHide();
}

void StageManager::StepDragHoverAt(int hit, POINT screenPt) {
    const int prevHover = m_hoverIndex;
    const float prevProgress = m_dragHoverProgress;
    m_hoverIndex = hit;

    const std::wstring hitKey =
        (hit >= 0 && static_cast<size_t>(hit) < m_cards.size()) ? m_cards[hit].appKey : L"";
    const ULONGLONG now = GetTickCount64();
    const std::wstring switchKey = m_dragHover.Update(hitKey, now);

    if (!switchKey.empty()) {
        EnsureDragHoverTimer(false);
        m_dragHoverProgress = 0.0f;
        const bool shiftHeld = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        ActivateAppGroupForDragInternal(switchKey, shiftHeld, screenPt, true);
        return;
    }

    const bool needTick =
        !hitKey.empty() && (hitKey != m_dragHover.blockedKey) &&
        (!m_dragHover.hoverKey.empty() || now < m_dragHover.cooldownUntilMs);
    EnsureDragHoverTimer(needTick);

    m_dragHoverProgress = m_dragHover.Progress(now);
    if (m_hoverIndex != prevHover || std::fabs(m_dragHoverProgress - prevProgress) > 0.015f) {
        Redraw();
    }
}

void StageManager::ActivateAppGroupForDrag(const std::wstring& appKey, bool addToStage) {
    ActivateAppGroupForDragInternal(appKey, addToStage, POINT{0, 0}, false);
}

void StageManager::ActivateAppGroupForDragInternal(const std::wstring& appKey, bool addToStage,
                                                   POINT screenPt, bool fromStrip) {
    if (appKey.empty() || !m_enabled) return;
    auto it = std::find_if(m_apps.begin(), m_apps.end(),
                           [&](const TrackedApp& a) { return a.key == appKey; });
    if (it == m_apps.end()) return;

    const ULONGLONG now = GetTickCount64();
    m_pendingActiveKey = appKey;
    m_activationGraceUntilMs = now + 1200;
    m_dragDeferMinimize = true;
    m_dragReleaseTimeMs = 0;
    m_logic.ActivateGroup(appKey, addToStage);

    LOG(L"StageManager: drag-hover switch -> %s (merge=%d fromStrip=%d)", appKey.c_str(),
        addToStage ? 1 : 0, fromStrip ? 1 : 0);

    for (const auto& w : it->windows) {
        if (w.hwnd && IsWindow(w.hwnd)) {
            m_minimizedByUs.erase(w.hwnd);
            Launcher::ActivateWindow(w.hwnd);
            if (GetForegroundWindow() != w.hwnd) {
                SetWindowPos(w.hwnd, HWND_TOP, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
        }
    }

    ApplyStageVisibility();
    RebuildCards();

    if (fromStrip) {
        // 记录切换后当前光标下方新冒出的卡片 key，防乒乓误切回原窗口
        std::wstring replacementKey;
        if (m_stripHwnd && !m_cards.empty()) {
            POINT cl = screenPt;
            if (ScreenToClient(m_stripHwnd, &cl)) {
                const int newHit = HitTestCard(static_cast<float>(cl.x) / m_dpiScale,
                                               static_cast<float>(cl.y) / m_dpiScale);
                if (newHit >= 0 && static_cast<size_t>(newHit) < m_cards.size()) {
                    replacementKey = m_cards[newHit].appKey;
                    m_hoverIndex = newHit;
                }
            }
        }
        m_dragHover.MarkSwitched(replacementKey, now);
        m_dragHoverProgress = 0.0f;
        Redraw();
    }

    EnsureDragFinishTimer(true);
}

void StageManager::OnDragHoverTimer() {
    if (!m_enabled || !m_dragOverStrip || !m_stripHwnd || m_cards.empty()) {
        EnsureDragHoverTimer(false);
        return;
    }
    if (!IsAnyDragMouseButtonDown()) {
        HandleStripDragLeave();
        return;
    }
    POINT curPt{};
    RECT stripRc{};
    if (!GetCursorPos(&curPt) || !GetWindowRect(m_stripHwnd, &stripRc) || !PtInRect(&stripRc, curPt)) {
        HandleStripDragLeave();
        return;
    }
    POINT clientPt = curPt;
    if (!ScreenToClient(m_stripHwnd, &clientPt)) return;
    const float lx = static_cast<float>(clientPt.x) / m_dpiScale;
    const float ly = static_cast<float>(clientPt.y) / m_dpiScale;
    StepDragHoverAt(HitTestCard(lx, ly), curPt);
}

void StageManager::OnDragFinishTimer() {
    if (!m_enabled || !m_dragDeferMinimize) {
        EnsureDragFinishTimer(false);
        return;
    }

    if (m_dragOverStrip || IsAnyDragMouseButtonDown()) {
        m_dragReleaseTimeMs = 0;
        return;
    }

    const ULONGLONG now = GetTickCount64();
    if (m_dragReleaseTimeMs == 0) {
        m_dragReleaseTimeMs = now;
        return;
    }
    if (now - m_dragReleaseTimeMs < kDragPostDropSettleMs) {
        return;
    }

    m_dragDeferMinimize = false;
    m_dragReleaseTimeMs = 0;
    EnsureDragFinishTimer(false);

    // 拖放结束后确保切出的目标窗口真正获得前景焦点，再把旧源窗口安全收拢回左侧
    if (!m_pendingActiveKey.empty() && m_logic.IsActive(m_pendingActiveKey)) {
        auto it = std::find_if(m_apps.begin(), m_apps.end(),
                               [&](const TrackedApp& a) { return a.key == m_pendingActiveKey; });
        if (it != m_apps.end()) {
            const HWND fg = GetForegroundWindow();
            bool fgInActive = false;
            for (const auto& app : m_apps) {
                if (!m_logic.IsActive(app.key)) continue;
                for (const auto& w : app.windows) {
                    if (w.hwnd && (w.hwnd == fg || GetAncestor(fg, GA_ROOTOWNER) == w.hwnd)) {
                        fgInActive = true;
                        break;
                    }
                }
                if (fgInActive) break;
            }
            if (!fgInActive) {
                for (const auto& w : it->windows) {
                    if (w.hwnd && IsWindow(w.hwnd)) {
                        Launcher::ActivateWindow(w.hwnd);
                        break;
                    }
                }
            }
        }
        m_activationGraceUntilMs = now + 700;
    }

    ApplyStageVisibility();
    RebuildCards();
    NudgeActiveStageWindowsAwayFromStrip();
    CheckAutoHide();
}
