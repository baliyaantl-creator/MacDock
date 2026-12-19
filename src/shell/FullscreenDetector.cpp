#include "pch.h"

#include "shell/FullscreenDetector.h"

namespace {

bool IsDesktopOrShellClass(HWND hwnd) {
    wchar_t cls[96]{};
    GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
    if (wcsncmp(cls, L"MacDock", 7) == 0) return true;
    return wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0 ||
           wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0;
}

bool GetVisualWindowRect(HWND hwnd, RECT& outRc) {
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &outRc, sizeof(outRc)))) {
        return true;
    }
    return GetWindowRect(hwnd, &outRc) != FALSE;
}

bool IsIgnoredFullscreenOverlay(HWND fg) {
    const LONG_PTR ex = GetWindowLongPtrW(fg, GWL_EXSTYLE);
    if ((ex & WS_EX_TOOLWINDOW) != 0 && (ex & WS_EX_APPWINDOW) == 0) return true;
    if ((ex & WS_EX_NOACTIVATE) != 0 && (ex & WS_EX_APPWINDOW) == 0) return true;
    if ((ex & WS_EX_TRANSPARENT) != 0) return true;

    wchar_t cls[96]{};
    GetClassNameW(fg, cls, ARRAYSIZE(cls));
    return wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0 ||
           wcscmp(cls, L"CEF-OSC-WIDGET") == 0 ||
           wcscmp(cls, L"ApplicationManager_DesktopShellWindow") == 0 ||
           wcscmp(cls, L"MultitaskingViewFrame") == 0 ||
           wcscmp(cls, L"ForegroundStaging") == 0;
}

bool IsTrueFullscreenWindow(HWND fg, HMONITOR monitor, const RECT& monRect) {
    if (!fg || !IsWindowVisible(fg) || IsIconic(fg) || IsDesktopOrShellClass(fg)) return false;
    if (IsIgnoredFullscreenOverlay(fg)) return false;
    if (MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST) != monitor) return false;

    // 关键修复：普通最大化窗口（含无边框/自绘标题栏的 Electron/Qt/WPF 应用）同样带有 WS_MAXIMIZE，
    // 而真正的无边框全屏游戏与 F11 浏览器全屏会去掉最大化状态直接覆盖显示器。
    if (IsZoomed(fg)) return false;

    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(fg, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
        return false;
    }

    RECT visRc{};
    if (!GetVisualWindowRect(fg, visRc) || visRc.right <= visRc.left || visRc.bottom <= visRc.top) {
        return false;
    }
    const bool coversMonitor =
        visRc.left <= monRect.left && visRc.top <= monRect.top &&
        visRc.right >= monRect.right && visRc.bottom >= monRect.bottom;
    if (!coversMonitor) return false;

    const LONG_PTR style = GetWindowLongPtrW(fg, GWL_STYLE);
    const bool hasWindowChrome =
        ((style & WS_CAPTION) == WS_CAPTION) || ((style & WS_THICKFRAME) != 0);

    // 若窗口仍带标准框架样式但未最大化，仅当其客户区本身真正铺满整个显示器时才视作全屏。
    if (hasWindowChrome) {
        RECT clientRc{};
        if (!GetClientRect(fg, &clientRc)) return false;
        POINT tl{clientRc.left, clientRc.top};
        POINT br{clientRc.right, clientRc.bottom};
        if (!ClientToScreen(fg, &tl) || !ClientToScreen(fg, &br)) return false;
        if (tl.x > monRect.left || tl.y > monRect.top || br.x < monRect.right || br.y < monRect.bottom) {
            return false;
        }
    }
    return true;
}

struct OcclusionQuery {
    DWORD selfPid = 0;
    HMONITOR monitor = nullptr;
    RECT monitorRect{};
    RECT dockRect{};
    bool fullscreen = false;
    bool occluded = false;
};

BOOL CALLBACK CheckOcclusionProc(HWND hwnd, LPARAM lParam) {
    auto* q = reinterpret_cast<OcclusionQuery*>(lParam);
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0 || pid == q->selfPid) return TRUE;

    const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((ex & WS_EX_TOOLWINDOW) != 0 && (ex & WS_EX_APPWINDOW) == 0) return TRUE;

    // 先用零 IPC 的 GetWindowRect 做粗筛（GetWindowRect 包含隐形边框，必覆盖视觉边界），
    // 未与 Dock 相交的窗口直接跳过，避免对每个顶层窗口发起两次 DWM ALPC 查询。
    RECT rawRc{};
    if (!GetWindowRect(hwnd, &rawRc) || rawRc.right <= rawRc.left || rawRc.bottom <= rawRc.top) {
        return TRUE;
    }
    RECT coarseInter{};
    if (!IntersectRect(&coarseInter, &rawRc, &q->dockRect)) return TRUE;

    if (IsDesktopOrShellClass(hwnd)) return TRUE;

    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
        return TRUE;
    }

    RECT rc{};
    if (!GetVisualWindowRect(hwnd, rc)) return TRUE;
    if (rc.right <= rc.left || rc.bottom <= rc.top) return TRUE;

    RECT inter{};
    if (IntersectRect(&inter, &rc, &q->dockRect)) {
        q->occluded = true;
        return FALSE;  // 已确认遮挡，提前结束枚举
    }
    return TRUE;
}

}  // namespace

OcclusionState FullscreenDetector::Detect(HMONITOR monitor, const RECT& dockScreenRectPx) {
    OcclusionState res{};

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(monitor, &mi)) return res;

    const DWORD selfPid = GetCurrentProcessId();
    bool fgOccluded = false;

    // 1. 优先检查前台窗口：精准区分真正全屏（无边框/F11/游戏）与普通最大化窗口，
    //    若已与 Dock 相交还可提前跳过全桌面 EnumWindows。
    if (HWND fg = GetForegroundWindow()) {
        DWORD fgPid = 0;
        GetWindowThreadProcessId(fg, &fgPid);
        if (fgPid != 0 && fgPid != selfPid && IsWindowVisible(fg) && !IsIconic(fg) &&
            !IsDesktopOrShellClass(fg)) {
            if (IsTrueFullscreenWindow(fg, monitor, mi.rcMonitor)) {
                res.fullscreen = true;
                res.occluded = true;
                return res;
            }

            RECT fgRect{};
            if (GetWindowRect(fg, &fgRect) && fgRect.right > fgRect.left && fgRect.bottom > fgRect.top) {
                const LONG_PTR ex = GetWindowLongPtrW(fg, GWL_EXSTYLE);
                RECT coarseInter{};
                if (((ex & WS_EX_TOOLWINDOW) == 0 || (ex & WS_EX_APPWINDOW) != 0) &&
                    IntersectRect(&coarseInter, &fgRect, &dockScreenRectPx)) {
                    DWORD cloaked = 0;
                    if (FAILED(DwmGetWindowAttribute(fg, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) ||
                        cloaked == 0) {
                        RECT visRc{};
                        RECT visInter{};
                        if (GetVisualWindowRect(fg, visRc) &&
                            IntersectRect(&visInter, &visRc, &dockScreenRectPx)) {
                            fgOccluded = true;
                        }
                    }
                }
            }
        }
    }

    // 2. 系统通知状态检测（捕获独占 Direct3D 全屏游戏 / 演示模式），常规 1 秒节流避免高频 Shell IPC；
    //    若上一轮正处于全屏状态则立即刷新，确保退出独占全屏时第一时间恢复 Dock 与菜单栏。
    static ULONGLONG s_lastQunsTick = 0;
    static bool s_lastQunsFullscreen = false;
    const ULONGLONG now = GetTickCount64();
    if (s_lastQunsTick == 0 || s_lastQunsFullscreen || now - s_lastQunsTick >= 1000) {
        s_lastQunsTick = now;
        QUERY_USER_NOTIFICATION_STATE quns{};
        s_lastQunsFullscreen =
            SUCCEEDED(SHQueryUserNotificationState(&quns)) &&
            (quns == QUNS_RUNNING_D3D_FULL_SCREEN || quns == QUNS_PRESENTATION_MODE);
    }
    if (s_lastQunsFullscreen) {
        res.fullscreen = true;
        res.occluded = true;
        return res;
    }

    // 前台窗口已遮挡 Dock 时直接返回，省去全桌面 EnumWindows
    if (fgOccluded) {
        res.occluded = true;
        return res;
    }

    // 3. 普通窗口 / 最大化窗口遮挡 Dock 底部区域检测
    OcclusionQuery q;
    q.selfPid = selfPid;
    q.monitor = monitor;
    q.monitorRect = mi.rcMonitor;
    q.dockRect = dockScreenRectPx;
    EnumWindows(&CheckOcclusionProc, reinterpret_cast<LPARAM>(&q));
    res.occluded = q.occluded;
    return res;
}
