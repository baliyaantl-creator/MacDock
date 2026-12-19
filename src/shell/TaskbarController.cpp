#include "pch.h"

#include "core/Log.h"
#include "shell/TaskbarController.h"

namespace {

constexpr wchar_t kGuardClass[] = L"MacDockTaskbarGuard";

std::atomic<bool> g_taskbarHidden{false};
std::atomic<bool> g_savedAutoHideValid{false};
std::atomic<UINT> g_savedAutoHideState{0};

bool IsSystemTaskbarClass(HWND hwnd) {
    if (!hwnd) return false;
    wchar_t cls[64]{};
    if (GetClassNameW(hwnd, cls, ARRAYSIZE(cls)) == 0) return false;
    return wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0;
}

void SuppressSingleTaskbar(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    EnableWindow(hwnd, FALSE);
    ShowWindow(hwnd, SW_HIDE);
    SetWindowPos(hwnd, HWND_BOTTOM, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_HIDEWINDOW);
}

void RestoreSingleTaskbar(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    EnableWindow(hwnd, TRUE);
    ShowWindow(hwnd, SW_SHOW);
    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void SetExplorerAutoHideState(bool enableAutoHide) {
    HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!primary) return;

    APPBARDATA abd{};
    abd.cbSize = sizeof(abd);
    abd.hWnd = primary;

    if (enableAutoHide) {
        if (!g_savedAutoHideValid.exchange(true)) {
            const UINT cur = static_cast<UINT>(SHAppBarMessage(ABM_GETSTATE, &abd));
            g_savedAutoHideState.store(cur);
        }
        abd.lParam = ABS_AUTOHIDE;
        SHAppBarMessage(ABM_SETSTATE, &abd);
    } else if (g_savedAutoHideValid.exchange(false)) {
        abd.lParam = static_cast<LPARAM>(g_savedAutoHideState.load());
        SHAppBarMessage(ABM_SETSTATE, &abd);
    }
}

void SetAllTaskbarWindowsVisible(bool visible) {
    if (!visible) {
        g_taskbarHidden.store(true);
        // 先切换系统自动隐藏标志以释放底部 48px 工作区，避免最大化窗口下方留出空洞
        SetExplorerAutoHideState(true);
        if (HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr)) {
            SuppressSingleTaskbar(primary);
        }
        HWND secondary = nullptr;
        while ((secondary = FindWindowExW(nullptr, secondary, L"Shell_SecondaryTrayWnd", nullptr)) != nullptr) {
            SuppressSingleTaskbar(secondary);
        }
    } else {
        g_taskbarHidden.store(false);
        SetExplorerAutoHideState(false);
        if (HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr)) {
            RestoreSingleTaskbar(primary);
        }
        HWND secondary = nullptr;
        while ((secondary = FindWindowExW(nullptr, secondary, L"Shell_SecondaryTrayWnd", nullptr)) != nullptr) {
            RestoreSingleTaskbar(secondary);
        }
    }
}

}  // namespace

TaskbarController::~TaskbarController() {
    RestoreAll();
    if (m_guardHwnd) {
        DestroyWindow(m_guardHwnd);
        m_guardHwnd = nullptr;
    }
}

void TaskbarController::EmergencyRestoreTaskbar() {
    if (g_taskbarHidden.exchange(false)) {
        SetAllTaskbarWindowsVisible(true);
    }
}

void TaskbarController::Initialize(HINSTANCE hInst, HWND dockInputHwnd) {
    m_hInst = hInst;
    m_dockInputHwnd = dockInputHwnd;
    if (m_guardHwnd || !hInst) return;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = &TaskbarController::GuardWndProc;
    wc.lpszClassName = kGuardClass;
    RegisterClassExW(&wc);

    // 底部 3px 隐形防唤起护盾：拦截鼠标触底事件，防止 Explorer 边缘热区把隐藏任务栏重新弹起
    m_guardHwnd = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
        kGuardClass, L"MacDockTaskbarGuard", WS_POPUP, 0, 0, 100, 3, nullptr, nullptr, hInst, nullptr);
}

void TaskbarController::Apply(TaskbarMode mode, HWND ownerHwnd, HMONITOR monitor, int reserveExtentPx,
                              UINT edge) {
    m_ownerHwnd = ownerHwnd;
    m_monitor = monitor;
    m_reserveExtentPx = std::max(32, reserveExtentPx);
    m_edge = edge;

    if (m_mode != mode) {
        if (m_appBarRegistered) UnregisterAppBar();
        if (m_hiddenByUs) {
            UninstallWatchdog();
            SetSystemTaskbarsVisible(true);
        }
        m_mode = mode;
    }

    switch (m_mode) {
        case TaskbarMode::Keep:
            UninstallWatchdog();
            UpdateEdgeGuard();
            break;
        case TaskbarMode::Hide:
            SetSystemTaskbarsVisible(false);
            InstallWatchdog();
            UpdateEdgeGuard();
            break;
        case TaskbarMode::AppBar:
            UninstallWatchdog();
            UpdateEdgeGuard();
            RegisterAppBar();
            break;
    }
}

void TaskbarController::EnforceHidden() {
    if (!m_hiddenByUs) return;
    if (HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr)) {
        if (IsWindowVisible(primary) || IsWindowEnabled(primary)) {
            SuppressSingleTaskbar(primary);
        }
    }
    HWND secondary = nullptr;
    while ((secondary = FindWindowExW(nullptr, secondary, L"Shell_SecondaryTrayWnd", nullptr)) != nullptr) {
        if (IsWindowVisible(secondary) || IsWindowEnabled(secondary)) {
            SuppressSingleTaskbar(secondary);
        }
    }
    UpdateEdgeGuard();
}

void TaskbarController::SetFullscreenPaused(bool fullscreen) {
    if (m_fullscreenPaused == fullscreen) return;
    m_fullscreenPaused = fullscreen;
    UpdateEdgeGuard();
}

void TaskbarController::SetSystemTaskbarTemporaryVisible(bool visible) {
    if (visible) {
        UninstallWatchdog();
        SetSystemTaskbarsVisible(true);
    } else {
        SetSystemTaskbarsVisible(false);
        InstallWatchdog();
    }
    UpdateEdgeGuard();
}

void TaskbarController::RestoreAll() {
    UninstallWatchdog();
    if (m_appBarRegistered) UnregisterAppBar();
    if (m_hiddenByUs) SetSystemTaskbarsVisible(true);
    m_mode = TaskbarMode::Keep;
    UpdateEdgeGuard();
}

void TaskbarController::HandleTaskbarCreated() {
    LOG(L"TaskbarController: Explorer restarted, reapplying mode %d", static_cast<int>(m_mode));
    if (m_mode == TaskbarMode::Hide) {
        UninstallWatchdog();
        SetSystemTaskbarsVisible(false);
        InstallWatchdog();
        UpdateEdgeGuard();
    } else if (m_mode == TaskbarMode::AppBar) {
        m_appBarRegistered = false;
        RegisterAppBar();
    }
}

void TaskbarController::HandleAppBarCallback(WPARAM wParam, LPARAM) {
    if (wParam == ABN_POSCHANGED && m_appBarRegistered) {
        RegisterAppBar();
    }
}

void TaskbarController::SetSystemTaskbarsVisible(bool visible) {
    SetAllTaskbarWindowsVisible(visible);
    m_hiddenByUs = !visible;
}

void TaskbarController::InstallWatchdog() {
    if (m_watchdogShowHook || m_watchdogLocHook) return;
    constexpr DWORD flags = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS;
    DWORD explorerPid = 0;
    if (HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr)) {
        GetWindowThreadProcessId(primary, &explorerPid);
    }
    // 仅订阅 Explorer 进程的 SHOW 与 LOCATIONCHANGE，避免接收全系统所有应用的移动/重排/焦点事件
    m_watchdogShowHook = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, nullptr,
                                         &TaskbarController::TaskbarWatchdogProc, explorerPid, 0, flags);
    m_watchdogLocHook = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, nullptr,
                                        &TaskbarController::TaskbarWatchdogProc, explorerPid, 0, flags);
}

void TaskbarController::UninstallWatchdog() {
    if (m_watchdogShowHook) {
        UnhookWinEvent(m_watchdogShowHook);
        m_watchdogShowHook = nullptr;
    }
    if (m_watchdogLocHook) {
        UnhookWinEvent(m_watchdogLocHook);
        m_watchdogLocHook = nullptr;
    }
}

void CALLBACK TaskbarController::TaskbarWatchdogProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject,
                                                     LONG idChild, DWORD, DWORD) {
    if (!g_taskbarHidden.load() || !hwnd) return;
    if (idObject != OBJID_WINDOW || idChild != CHILDID_SELF) return;
    if (event != EVENT_OBJECT_SHOW && event != EVENT_OBJECT_LOCATIONCHANGE) return;
    if (IsSystemTaskbarClass(hwnd)) {
        SuppressSingleTaskbar(hwnd);
    }
}

LRESULT CALLBACK TaskbarController::GuardWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (msg == WM_MOUSEMOVE || msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP || msg == WM_RBUTTONUP) {
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void TaskbarController::UpdateEdgeGuard() {
    if (!m_guardHwnd) return;
    if (!m_hiddenByUs || m_fullscreenPaused) {
        if (m_guardVisible || IsWindowVisible(m_guardHwnd)) {
            ShowWindow(m_guardHwnd, SW_HIDE);
        }
        m_guardVisible = false;
        return;
    }

    HMONITOR mon = m_monitor ? m_monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return;

    const int width = std::max(320, static_cast<int>(mi.rcMonitor.right - mi.rcMonitor.left));
    constexpr int kGuardHeight = 3;
    const RECT desired{mi.rcMonitor.left, mi.rcMonitor.bottom - kGuardHeight, mi.rcMonitor.left + width,
                       mi.rcMonitor.bottom};
    const HWND insertAfter = (m_dockInputHwnd && IsWindow(m_dockInputHwnd)) ? m_dockInputHwnd : HWND_TOPMOST;

    if (m_guardVisible && IsWindowVisible(m_guardHwnd) && EqualRect(&m_guardRect, &desired) &&
        m_guardInsertAfter == insertAfter) {
        // 校验防唤起护盾是否意外浮到 Dock 输入热区窗口上方（否则会吞掉触底唤出事件）
        bool guardAboveInput = false;
        if (m_dockInputHwnd && IsWindow(m_dockInputHwnd) &&
            (GetWindowLongPtrW(m_dockInputHwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0) {
            HWND walk = GetWindow(m_guardHwnd, GW_HWNDNEXT);
            for (int step = 0; walk && step < 24; ++step, walk = GetWindow(walk, GW_HWNDNEXT)) {
                if (walk == m_dockInputHwnd) {
                    guardAboveInput = true;
                    break;
                }
            }
        }
        if (!guardAboveInput) return;
    }

    m_guardVisible = true;
    m_guardRect = desired;
    m_guardInsertAfter = insertAfter;
    SetWindowPos(m_guardHwnd, insertAfter, desired.left, desired.top, width, kGuardHeight,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void TaskbarController::RegisterAppBar() {
    if (!m_ownerHwnd || !m_monitor) return;

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(m_monitor, &mi)) return;

    APPBARDATA abd{};
    abd.cbSize = sizeof(abd);
    abd.hWnd = m_ownerHwnd;
    abd.uCallbackMessage = AppBarCallbackMessage();

    if (!m_appBarRegistered) {
        if (SHAppBarMessage(ABM_NEW, &abd)) {
            m_appBarRegistered = true;
        } else {
            LOG(L"TaskbarController: ABM_NEW failed");
            return;
        }
    }

    abd.uEdge = m_edge;
    abd.rc = mi.rcMonitor;
    auto clampEdge = [&]() {
        if (m_edge == ABE_LEFT) {
            abd.rc.right = abd.rc.left + m_reserveExtentPx;
        } else if (m_edge == ABE_RIGHT) {
            abd.rc.left = abd.rc.right - m_reserveExtentPx;
        } else if (m_edge == ABE_TOP) {
            abd.rc.bottom = abd.rc.top + m_reserveExtentPx;
        } else {
            abd.rc.top = abd.rc.bottom - m_reserveExtentPx;
        }
    };
    clampEdge();
    SHAppBarMessage(ABM_QUERYPOS, &abd);
    clampEdge();
    SHAppBarMessage(ABM_SETPOS, &abd);
}

void TaskbarController::UnregisterAppBar() {
    if (!m_appBarRegistered || !m_ownerHwnd) return;
    APPBARDATA abd{};
    abd.cbSize = sizeof(abd);
    abd.hWnd = m_ownerHwnd;
    SHAppBarMessage(ABM_REMOVE, &abd);
    m_appBarRegistered = false;
}
