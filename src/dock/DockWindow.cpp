#include "pch.h"

#include "core/Log.h"
#include "core/MathUtil.h"
#include "core/StringUtil.h"
#include "dock/DockWindow.h"
#include "render/LiquidGlass.h"
#include "resource.h"
#include "shell/Launcher.h"
#include "shell/SystemAudio.h"
#include "shell/SystemControl.h"
#include "ui/LaunchpadWidgetLogic.h"
#include "ui/MacAppIcons.h"

#ifndef DWMWA_USE_HOSTBACKDROPBRUSH
#define DWMWA_USE_HOSTBACKDROPBRUSH 17
#endif

namespace {

constexpr wchar_t kRenderClass[] = L"MacDockRenderWindow";
constexpr wchar_t kInputClass[] = L"MacDockInputWindow";

constexpr UINT kTrayMessage = WM_APP + 1;
constexpr UINT kRecycleMessage = WM_APP + 2;
constexpr UINT kWindowEventMessage = WM_APP + 3;
constexpr UINT kToastInterceptedMessage = WM_APP + 4;
constexpr UINT kTrayId = 1001;

constexpr UINT_PTR kTimerWindowSync = 1;
constexpr UINT_PTR kTimerOcclusion = 2;
constexpr UINT_PTR kTimerToastFetch = 3;
constexpr UINT_PTR kTimerToastDispatch = 4;

constexpr float kMusicCapsuleWidthDip = 212.0f;

constexpr int kMenuCmdOpen = 100;
constexpr int kMenuCmdPinToggle = 101;
constexpr int kMenuCmdOpenLocation = 102;
constexpr int kMenuCmdCloseApp = 103;
constexpr int kMenuCmdForceQuit = 104;
constexpr int kMenuCmdEmptyTrash = 105;
constexpr int kMenuCmdChooseIcon = 106;
constexpr int kMenuCmdResetIcon = 107;
constexpr int kMenuCmdOpenFolder = 108;
constexpr int kMenuCmdUninstall = 109;
constexpr int kMenuCmdMusicPrev = 120;
constexpr int kMenuCmdMusicPlay = 121;
constexpr int kMenuCmdMusicNext = 122;
constexpr int kMenuCmdMusicOpenPlayer = 123;
constexpr int kMenuCmdMusicChooseApp = 124;
constexpr int kMenuCmdMoveLeft = 130;
constexpr int kMenuCmdMoveRight = 131;
constexpr int kMenuCmdHideRightMod = 132;
constexpr int kMenuCmdChooseStackFolder = 133;
constexpr int kMenuCmdResetStackFolder = 134;
constexpr int kMenuCmdChooseModIcon = 135;
constexpr int kMenuCmdResetModIcon = 136;
constexpr int kMenuCmdWindowBase = 1000;

constexpr int kGlobalCmdSettings = 2000;
constexpr int kGlobalCmdStageManager = 2001;
constexpr int kGlobalCmdMenuBar = 2002;
constexpr int kGlobalCmdControlCenter = 2003;
constexpr int kGlobalCmdMissionControl = 2004;
constexpr int kGlobalCmdLaunchpad = 2005;
constexpr int kGlobalCmdTaskbarKeep = 2006;
constexpr int kGlobalCmdTaskbarAppBar = 2007;
constexpr int kGlobalCmdTaskbarHide = 2008;
constexpr int kGlobalCmdSmartHide = 2009;
constexpr int kGlobalCmdReload = 2010;
constexpr int kGlobalCmdExit = 2011;
constexpr int kGlobalCmdWidgets = 2012;
constexpr int kGlobalCmdNotifCenter = 2013;
constexpr int kGlobalCmdAddDockItem = 2014;
constexpr int kGlobalCmdDynamicIsland = 2015;
constexpr int kGlobalCmdSpotlight = 2016;
constexpr int kGlobalCmdTrafficLights = 2017;
constexpr int kGlobalCmdDesktopIcons = 2018;
constexpr int kGlobalCmdRestoreRightMods = 2019;

float ComputeContainerThicknessDip(const DockConfig& cfg) {
    const float maxIcon = cfg.iconSize * cfg.magnification;
    return cfg.bottomMargin + cfg.paddingY * 2.0f + maxIcon + 116.0f;
}

TaskbarMode ParseTaskbarMode(const std::wstring& s) {
    if (s == L"hide") return TaskbarMode::Hide;
    if (s == L"appbar") return TaskbarMode::AppBar;
    return TaskbarMode::Keep;
}

bool IsExistingDirectoryPath(const std::wstring& target) {
    const std::wstring expanded = Str::ExpandEnv(target);
    if (expanded.size() < 2 || expanded[1] != L':') return false;
    const DWORD attr = GetFileAttributesW(expanded.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool IsBuiltinProceduralSlot(DockSlotKind k) {
    return k == DockSlotKind::Launchpad || k == DockSlotKind::Music || k == DockSlotKind::Tray ||
           k == DockSlotKind::Power;
}

bool IsRightAnchorSlot(DockSlotKind k) {
    return k == DockSlotKind::Music || k == DockSlotKind::Stack || k == DockSlotKind::Tray ||
           k == DockSlotKind::Power || k == DockSlotKind::Trash;
}

bool IsDraggableSlot(DockSlotKind k) {
    return k == DockSlotKind::Pinned || IsRightAnchorSlot(k);
}

std::wstring RightModuleIdForSlot(DockSlotKind k) {
    switch (k) {
        case DockSlotKind::Music: return L"music";
        case DockSlotKind::Stack: return L"downloads";
        case DockSlotKind::Tray: return L"tray";
        case DockSlotKind::Power: return L"power";
        case DockSlotKind::Trash: return L"trash";
        default: return L"";
    }
}

bool IsProcessAlive(DWORD pid) {
    if (pid == 0) return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    DWORD exitCode = 0;
    const bool alive = GetExitCodeProcess(h, &exitCode) && exitCode == STILL_ACTIVE;
    CloseHandle(h);
    return alive;
}

bool WidgetsChanged(const std::vector<WidgetConfig>& a, const std::vector<WidgetConfig>& b) {
    if (a.size() != b.size()) return true;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].id != b[i].id || a[i].type != b[i].type || a[i].enabled != b[i].enabled ||
            a[i].collapsed != b[i].collapsed || std::fabs(a[i].x - b[i].x) > 1.0f ||
            std::fabs(a[i].y - b[i].y) > 1.0f) {
            return true;
        }
    }
    return false;
}

}  // namespace

DockWindow::~DockWindow() {
    m_notificationFeed.ConfigureNativeToastSuppression(false, nullptr, 0);
    m_trafficLights.Shutdown();
    m_hotkeys.ConfigureStageSwitcher(false, L"alt+tab");
    m_windowTracker.Stop();
    m_recycleBin.Unregister();
    m_stageManager.RestoreAllManagedWindows();
    m_menuBar.Shutdown();
    m_taskbar.RestoreAll();
    RevokeExternalDropTarget();
    RemoveTrayIcon();
    if (m_inputHwnd) DestroyWindow(m_inputHwnd);
    if (m_renderHwnd) DestroyWindow(m_renderHwnd);
}

void DockWindow::Create(HINSTANCE hInst, const DockConfig& config, WakeCallback onWake) {
    m_hInst = hInst;
    m_config = config;
    m_onWake = std::move(onWake);
    m_theme = Theme::Detect();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = &DockWindow::RenderWndProc;
    wc.lpszClassName = kRenderClass;
    RegisterClassExW(&wc);

    wc.lpfnWndProc = &DockWindow::InputWndProc;
    wc.lpszClassName = kInputClass;
    RegisterClassExW(&wc);

    m_renderHwnd = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW |
            WS_EX_TOPMOST | WS_EX_NOACTIVATE,
        kRenderClass, L"MacDock", WS_POPUP, 0, 0, 100, 100, nullptr, nullptr, hInst, this);
    if (!m_renderHwnd) winrt::throw_last_error();

    m_inputHwnd = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
        kInputClass, L"MacDockInput", WS_POPUP, 0, 0, 100, 100, nullptr, nullptr, hInst, this);
    if (!m_inputHwnd) winrt::throw_last_error();

    const BOOL enableHostBackdrop = TRUE;
    DwmSetWindowAttribute(m_renderHwnd, DWMWA_USE_HOSTBACKDROPBRUSH, &enableHostBackdrop,
                          sizeof(enableHostBackdrop));

    UpdateMonitorMetrics();

    m_gfx.Create();
    m_comp.Initialize(m_renderHwnd, m_gfx);

    const auto& c = m_comp.GetCompositor();
    m_dockStage = c.CreateContainerVisual();
    m_plate.Initialize(m_comp);
    m_itemsLayer = c.CreateContainerVisual();
    m_dragLayer = c.CreateContainerVisual();
    m_effects.Initialize(m_comp, m_dpiScale, m_theme);
    m_effects.SetIndicatorStyle(m_config.indicatorStyle);
    m_tooltip.Initialize(m_comp, m_gfx, m_plate.HostBackdrop(), m_plate.BackdropSupported());
    m_contextMenu.Initialize(hInst, m_comp, m_gfx);
    m_genie.Initialize(hInst, m_comp, m_gfx, [this]() { Wake(); });

    m_trafficLights.Initialize(hInst, [this](HWND targetHwnd) {
        if (m_config.enableMinimizeAnim) {
            MinimizeHwndToDockWithGenie(targetHwnd);
        } else {
            Launcher::MinimizeWindow(targetHwnd);
        }
    });

    m_preview.Initialize(hInst, m_comp, m_gfx, {
        [](HWND h) { Launcher::ActivateWindow(h); },
        [](HWND h) { PostMessageW(h, WM_CLOSE, 0, 0); },
        [this]() {
            if (!m_pointerInside) {
                m_preview.Hide();
                m_previewShownIdx = -1;
            }
        },
    });

    m_musicPopup.Initialize(hInst, m_comp, m_gfx, m_mediaSession, {
        [this]() {
            if (!m_pointerInside) {
                m_musicPopup.Hide();
            }
        },
        [this]() { RefreshMusicSlotIfChanged(); },
        [this]() { OpenAssociatedMusicPlayer(); },
    });

    m_trayPopup.Initialize(hInst, m_comp, m_gfx, {
        [this]() { ToggleControlPanel(ControlPanelMode::Wifi, -1); },
        [this]() { ToggleControlPanel(ControlPanelMode::Bluetooth, -1); },
        [this]() { ToggleControlCenter(); },
        [this]() { ToggleNotificationCenter(); },
        [this]() { ToggleNativeTaskbarTemporary(); },
        [this]() { return m_taskbar.IsSystemTaskbarHidden(); },
        [this](const std::wstring& pinKey) { return IsTrayAppPinned(pinKey); },
        [this](const std::wstring& pinKey) { TogglePinTrayApp(pinKey); },
        [this]() { return m_config.menuBarTrayCollapsed; },
        [this]() { SetTrayCollapsed(!m_config.menuBarTrayCollapsed); },
    });

    m_stackPopup.Initialize(hInst, m_comp, m_gfx);

    m_settings.Initialize(hInst, m_comp, m_gfx, {
        [this](const DockConfig& updated, bool persist) { ApplyLiveConfig(updated, persist); },
        []() { Launcher::LaunchAsync(DockConfig::ConfigPath()); },
        [this]() {
            DeleteFileW(DockConfig::ConfigPath().c_str());
            ReloadConfig(DockConfig::LoadOrCreateDefault());
            m_settings.SyncConfig(m_config);
        },
        [this]() { ToggleControlCenter(); },
        [this]() { ToggleNotificationCenter(); },
        [this]() { ToggleLaunchpad(); },
        [this]() { ToggleSpotlight(); },
        [this]() { ToggleMissionControl(); },
        [this]() { RestoreSystemTaskbarPermanent(); },
        [this]() { m_weatherService.RequestRefresh(m_config.weatherCity, true); },
        [this]() { ChooseAndAddDockItem(); },
        [this]() { ChoosePreferredMusicApp(); },
        [this]() { ResetPreferredMusicApp(); },
        [this](HWND settingsHwnd) {
            if (m_config.enableMinimizeAnim) {
                const int dstX = m_windowLeftPx + static_cast<int>(std::lround((m_layout.plateX + m_layout.plateWidth * 0.5f) * m_dpiScale));
                const int dstY = m_windowTopPx + static_cast<int>(std::lround((m_layout.plateY + m_layout.plateHeight * 0.5f) * m_dpiScale));
                m_genie.MinimizeWindowWithGenie(settingsHwnd, dstX, dstY, m_monitor);
            } else {
                ShowWindow(settingsHwnd, SW_MINIMIZE);
            }
        },
    });

    m_taskbar.Initialize(hInst, m_inputHwnd);
    m_stageManager.Initialize(hInst, m_comp, m_gfx);
    m_stageSwitcher.Initialize(hInst, m_comp, m_gfx, [this](const TrackedApp& chosen) {
        if (m_config.stageManagerEnabled) {
            m_stageManager.ActivateAppGroup(chosen.key, false);
        } else {
            for (const auto& w : chosen.windows) {
                if (w.hwnd && IsWindow(w.hwnd)) Launcher::ActivateWindow(w.hwnd);
            }
        }
    });

    m_dynamicIsland.Initialize(hInst, m_comp, m_gfx, m_mediaSession, {
        [this]() { OpenAssociatedMusicPlayer(); },
        [this]() { ToggleNotificationCenter(); },
    });

    m_spotlight.Initialize(hInst, m_comp, m_gfx, {
        [this]() { ToggleStageManager(); },
        [this]() {
            ApplyTheme(!m_theme.dark ? Theme::Dark(m_theme.transparency) : Theme::Light(m_theme.transparency));
        },
        [this]() { ToggleDesktopIcons(); },
        [this]() { m_settings.Show(m_config, m_theme, m_dpiScale); },
        [this]() { ToggleLaunchpad(); },
    });

    m_menuBar.Initialize(hInst, m_comp, m_gfx, m_contextMenu, {
        [this]() { m_settings.Show(m_config, m_theme, m_dpiScale); },
        [this](ControlPanelMode mode, int anchorX) { ToggleControlPanel(mode, anchorX); },
        [this]() { ToggleNotificationCenter(); },
        [this]() { ToggleSpotlight(); },
        [this]() { ToggleLaunchpad(); },
        [this]() { ToggleMissionControl(); },
        [this]() { ToggleStageManager(); },
        [this]() { ToggleWindowTrafficLights(); },
        [this]() { ToggleDesktopIcons(); },
        [this]() { ToggleNativeTaskbarTemporary(); },
        [this](int ax, int ay) { ToggleTrayPopupAt(ax, ay, true); },
        [this](bool collapsed) { SetTrayCollapsed(collapsed); },
        [this](const std::wstring& pinKey) { TogglePinTrayApp(pinKey); },
        [this]() { return m_taskbar.IsSystemTaskbarHidden(); },
        [this]() { return m_config.stageManagerEnabled; },
        [this]() { return m_config.macWindowTrafficLights; },
        [this]() { return m_notificationFeed.UnreadCount(); },
        [this]() { return m_windowTracker.ForegroundWindow(); },
        [this]() {
            m_notificationFeed.ConfigureNativeToastSuppression(false, nullptr, 0);
            m_trafficLights.Shutdown();
            m_hotkeys.ConfigureStageSwitcher(false, L"alt+tab");
            m_stageManager.RestoreAllManagedWindows();
            m_taskbar.RestoreAll();
            PostQuitMessage(0);
        },
    });

    m_controlCenter.Initialize(hInst, m_comp, m_gfx, m_mediaSession, {
        [this]() { ToggleStageManager(); },
        [this]() {
            m_config.smartHide = !m_config.smartHide;
            m_config.Save();
            CheckOcclusion();
            m_settings.SyncConfig(m_config);
            Wake();
        },
        [this]() { ToggleNativeTaskbarTemporary(); },
        [this]() { ToggleWindowTrafficLights(); },
        [this]() { ToggleDynamicIsland(); },
        [this]() {
            m_config.desktopWidgetsEnabled = !m_config.desktopWidgetsEnabled;
            m_config.Save();
            ApplySuiteModules();
            m_settings.SyncConfig(m_config);
        },
        [this]() { ToggleDesktopIcons(); },
        [this](bool dark) {
            ApplyTheme(dark ? Theme::Dark(m_theme.transparency) : Theme::Light(m_theme.transparency));
        },
        [this]() { OpenAssociatedMusicPlayer(); },
        [this]() { m_settings.Show(m_config, m_theme, m_dpiScale, 2); },
        [this]() { m_menuBar.RefreshStatus(); },
    });

    m_missionControl.Initialize(hInst, m_comp, m_gfx, {
        [](HWND h) { Launcher::ActivateWindow(h); },
        [](HWND h) { PostMessageW(h, WM_CLOSE, 0, 0); },
        [this]() { ToggleStageManager(); },
        [this]() { return m_config.stageManagerEnabled; },
    });

    m_launchpad.Initialize(hInst, m_comp, m_gfx, m_contextMenu, {
        [this](const std::wstring& target) { return IsTargetPinned(target); },
        [this](const DockItemConfig& cfg) { return TogglePinFromLaunchpad(cfg); },
    });

    m_notificationCenter.Initialize(
        hInst, m_comp, m_gfx, m_notificationFeed,
        [this](const std::wstring& note) {
            m_config.quickNote = note;
            m_config.Save();
            m_desktopWidgets.SyncQuickNote(note);
        },
        [this]() {
            m_notificationCenter.Show(m_config.quickNote, m_monitor, m_dpiScale, m_theme);
        });

    m_desktopWidgets.Initialize(hInst, m_comp, m_gfx, m_weatherService, m_mediaSession, m_contextMenu, {
        [this](const std::wstring& id, float xDip, float yDip) {
            for (auto& w : m_config.widgets) {
                if (w.id == id) {
                    w.x = xDip;
                    w.y = yDip;
                    break;
                }
            }
            m_config.Save();
        },
        [this](const std::wstring& id, bool collapsed) {
            for (auto& w : m_config.widgets) {
                if (w.id == id) {
                    w.collapsed = collapsed;
                    break;
                }
            }
            m_config.Save();
            m_settings.SyncConfig(m_config);
        },
        [this](const std::wstring& id) {
            for (auto& w : m_config.widgets) {
                if (w.id == id) {
                    w.enabled = false;
                    break;
                }
            }
            m_config.Save();
            ApplySuiteModules();
            m_settings.SyncConfig(m_config);
        },
        [this]() { m_settings.Show(m_config, m_theme, m_dpiScale, 3); },
        [this](const std::wstring& note) {
            m_config.quickNote = note;
            m_config.Save();
            m_notificationCenter.SyncQuickNote(note);
        },
        [this]() { OpenAssociatedMusicPlayer(); },
    });

    m_hotkeys.Initialize(m_renderHwnd, [this](HotkeyAction act) { HandleHotkeyAction(act); });

    m_dockStage.Children().InsertAtTop(m_plate.Root());
    m_dockStage.Children().InsertAtTop(m_itemsLayer);
    m_dockStage.Children().InsertAtTop(m_dragLayer);

    m_comp.Root().Children().InsertAtTop(m_dockStage);
    m_comp.Root().Children().InsertAtTop(m_effects.Root());
    m_comp.Root().Children().InsertAtTop(m_tooltip.Root());

    m_recycleBin.Register(m_renderHwnd, kRecycleMessage);
    RegisterExternalDropTarget();

    ShowWindow(m_renderHwnd, SW_SHOWNOACTIVATE);
    ShowWindow(m_inputHwnd, SW_SHOWNOACTIVATE);
    SetWindowPos(m_inputHwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

    RebuildVisuals();
    ApplyTaskbarMode();
    ApplySuiteModules();

    m_mediaSession.RequestRefresh();
    m_notificationFeed.RequestRefresh();

    m_windowTracker.Start(m_renderHwnd, kWindowEventMessage);
    SyncRunningApps();

    SetTimer(m_renderHwnd, kTimerOcclusion, 260, nullptr);
    CreateTrayIcon();
    Wake();
}

void DockWindow::ReloadConfig(const DockConfig& config) {
    CancelDrag();
    m_contextMenu.Hide();
    m_preview.Hide();
    m_musicPopup.Hide();
    m_trayPopup.Hide();
    m_stackPopup.Hide();
    m_spotlight.Hide();
    m_tooltip.HideImmediately();
    m_config = config;
    UpdateMonitorMetrics(m_monitor);
    RebuildVisuals();
    ApplyTaskbarMode();
    ApplySuiteModules();
    SyncRunningApps();
    CheckOcclusion();
    m_settings.SyncConfig(m_config);
    Wake();
}

void DockWindow::HandleDeviceLost() {
    LOG(L"Handling D3D11/D2D device lost...");
    m_comp.ClearDeviceLost();
    m_gfx.Create();
    m_comp.SetRenderingDevice(m_gfx);
    m_plate.Redraw();
    m_effects.RebuildResources(m_dpiScale, m_theme);
    m_tooltip.RebuildResources(m_dpiScale, m_theme, m_plate.HostBackdrop(), m_plate.BackdropSupported());
    m_launchpad.InvalidateGpuIcons();
    m_musicTitleFmt = nullptr;
    m_musicLyricFmt = nullptr;
    m_lastMusicSig.clear();
    for (auto& item : m_items) {
        if (item->kind != DockSlotKind::Separator) UploadItemSurface(*item);
    }
    if (m_draggedItem) UploadItemSurface(*m_draggedItem);
    ApplySuiteModules();
    Wake();
}

void DockWindow::UpdateMonitorMetrics(HMONITOR preferredMonitor) {
    POINT anchor{0, 0};
    HMONITOR nextMon = preferredMonitor ? preferredMonitor : MonitorFromPoint(anchor, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(nextMon, &mi)) {
        // 显示器切换/分辨率变更时旧 HMONITOR 可能失效，先按旧左上角再按主显示器回退
        POINT fallbackPt{m_monitorLeftPx + 1, m_monitorTopPx + 1};
        nextMon = MonitorFromPoint(fallbackPt, MONITOR_DEFAULTTOPRIMARY);
        mi = {};
        mi.cbSize = sizeof(mi);
        if (!GetMonitorInfoW(nextMon, &mi)) {
            nextMon = MonitorFromPoint(anchor, MONITOR_DEFAULTTOPRIMARY);
            mi = {};
            mi.cbSize = sizeof(mi);
            if (!GetMonitorInfoW(nextMon, &mi)) {
                LOG(L"Dock: GetMonitorInfoW failed, keeping previous monitor metrics");
                return;
            }
        }
    }
    m_monitor = nextMon;

    UINT dpiX = 96;
    UINT dpiY = 96;
    if (FAILED(GetDpiForMonitor(m_monitor, MDT_EFFECTIVE_DPI, &dpiX, &dpiY))) {
        dpiX = GetDpiForWindow(m_renderHwnd);
        if (dpiX == 0) dpiX = 96;
    }
    m_dpiScale = static_cast<float>(dpiX) / 96.0f;

    m_monitorLeftPx = mi.rcMonitor.left;
    m_monitorTopPx = mi.rcMonitor.top;
    m_monitorRightPx = mi.rcMonitor.right;
    m_monitorBottomPx = mi.rcMonitor.bottom;
    const int monW = std::max(320, m_monitorRightPx - m_monitorLeftPx);
    const int monH = std::max(240, m_monitorBottomPx - m_monitorTopPx);

    const DockOrientation ori = DockLayout::ParseOrientation(m_config.dockPosition);
    const float thickDip = ComputeContainerThicknessDip(m_config);
    const int thickPx = std::max(120, static_cast<int>(std::ceil(thickDip * m_dpiScale)));

    if (ori == DockOrientation::Bottom) {
        m_windowLeftPx = m_monitorLeftPx;
        m_windowWidthPx = monW;
        m_windowHeightPx = std::min(monH, thickPx);
        m_windowTopPx = m_monitorBottomPx - m_windowHeightPx;
    } else if (ori == DockOrientation::Left) {
        m_windowLeftPx = m_monitorLeftPx;
        m_windowTopPx = m_monitorTopPx;
        m_windowWidthPx = std::min(monW, thickPx);
        m_windowHeightPx = monH;
    } else {
        m_windowWidthPx = std::min(monW, thickPx);
        m_windowLeftPx = m_monitorRightPx - m_windowWidthPx;
        m_windowTopPx = m_monitorTopPx;
        m_windowHeightPx = monH;
    }

    m_containerDipW = static_cast<float>(m_windowWidthPx) / m_dpiScale;
    m_containerDipH = static_cast<float>(m_windowHeightPx) / m_dpiScale;

    SetWindowPos(m_renderHwnd, HWND_TOPMOST, m_windowLeftPx, m_windowTopPx, m_windowWidthPx,
                 m_windowHeightPx, SWP_NOACTIVATE);
    m_lastInputRectPx = {};
}

void DockWindow::ApplyTaskbarMode() {
    const int reservePx = static_cast<int>(
        std::ceil((m_config.iconSize + m_config.paddingY * 2.0f + m_config.bottomMargin + 4.0f) * m_dpiScale));
    const DockOrientation ori = DockLayout::ParseOrientation(m_config.dockPosition);
    UINT edge = ABE_BOTTOM;
    if (ori == DockOrientation::Left) edge = ABE_LEFT;
    else if (ori == DockOrientation::Right) edge = ABE_RIGHT;
    m_taskbar.Apply(ParseTaskbarMode(m_config.taskbarMode), m_renderHwnd, m_monitor, reservePx, edge);
}

void DockWindow::ApplySuiteModules() {
    m_menuBar.Configure(m_config.menuBarEnabled, m_config.menuBarReserveTop, m_monitor, m_dpiScale, m_theme,
                        m_config.menuBarTrayCollapsed, m_config.pinnedTrayApps);
    m_dynamicIsland.Configure(m_config.dynamicIslandEnabled, m_config.islandStyle,
                              m_config.islandNotifications, m_monitor, m_dpiScale, m_theme,
                              m_config.menuBarEnabled);
    m_stageManager.Configure(m_config.stageManagerEnabled, m_config.stageManagerAutoHide,
                             m_config.stageManagerMaxGroups, m_monitor, m_dpiScale, m_theme,
                             m_config.menuBarEnabled);
    m_desktopWidgets.Configure(m_config.desktopWidgetsEnabled, m_config.widgets, m_config.weatherCity,
                               m_config.quickNote, m_config.launchpadOpacity, m_monitor, m_dpiScale, m_theme);
    m_trafficLights.SetEnabled(m_config.macWindowTrafficLights);
    m_notificationFeed.ConfigureNativeToastSuppression(m_config.suppressNativeToast, m_renderHwnd,
                                                       kToastInterceptedMessage);

    m_hotkeys.ConfigureLaunchpadHotkey(m_config.launchpadHotkey);
    m_hotkeys.ConfigureSpotlightHotkey(m_config.spotlightHotkey);
    m_hotkeys.SetHotkeysEnabled(m_config.enableGlobalHotkeys);
    m_hotkeys.SetHotCornersEnabled(m_config.enableHotCorners);
    m_hotkeys.ConfigureStageSwitcher(m_config.replaceAltTabWithStage, m_config.stageSwitcherHotkey);
}

void DockWindow::RebuildPlate() {
    const DockOrientation ori = DockLayout::ParseOrientation(m_config.dockPosition);
    PlateMetrics pm;
    pm.vertical = (ori != DockOrientation::Bottom);
    pm.thickness = static_cast<int>(std::lround((m_config.iconSize + m_config.paddingY * 2.0f) * m_dpiScale));
    pm.radius = std::round(m_config.cornerRadius * m_dpiScale);
    pm.blurSigma = m_config.blurRadius * m_dpiScale;
    pm.shadowSigma = std::max(3.0f, 7.2f * m_dpiScale);
    pm.shadowOffsetY = std::round(3.0f * m_dpiScale);
    pm.hairline = std::max(1, static_cast<int>(std::lround(1.0f * m_dpiScale)));
    pm.maxLength = pm.vertical ? m_windowHeightPx : m_windowWidthPx;
    pm.stylePreset = m_config.dockTheme;
    m_plate.Rebuild(pm, m_theme.WithGlassOpacity(m_config.glassOpacity));
    m_effects.SetIndicatorStyle(m_config.indicatorStyle);
}

void DockWindow::ApplyLiveConfig(const DockConfig& updated, bool persist) {
    const bool structuralChanged = (updated.showLaunchpadIcon != m_config.showLaunchpadIcon) ||
                                   (updated.showDockMusic != m_config.showDockMusic) ||
                                   (updated.showDockTray != m_config.showDockTray) ||
                                   (updated.showDockPower != m_config.showDockPower) ||
                                   (updated.showRecycleBin != m_config.showRecycleBin) ||
                                   (updated.showDownloadsStack != m_config.showDownloadsStack) ||
                                   (updated.dockPosition != m_config.dockPosition) ||
                                   (updated.useMacSystemIcons != m_config.useMacSystemIcons);
    const bool unpinnedChanged = (updated.showRunningUnpinned != m_config.showRunningUnpinned) ||
                                 (updated.enableMinimizeAnim != m_config.enableMinimizeAnim) ||
                                 (updated.pinnedAppsMoveToRight != m_config.pinnedAppsMoveToRight);
    const bool taskbarChanged = (updated.taskbarMode != m_config.taskbarMode);
    const bool hideChanged = (updated.smartHide != m_config.smartHide) ||
                             (updated.hideOnFullscreen != m_config.hideOnFullscreen);
    const bool launchpadOpacityChanged =
        LaunchpadWidgetLogic::OpacityChanged(m_config.launchpadOpacity, updated.launchpadOpacity);
    const bool plateChanged = (std::fabs(updated.iconSize - m_config.iconSize) > 0.01f) ||
                              (std::fabs(updated.cornerRadius - m_config.cornerRadius) > 0.01f) ||
                              (std::fabs(updated.magnification - m_config.magnification) > 0.01f) ||
                              (std::fabs(updated.blurRadius - m_config.blurRadius) > 0.01f) ||
                              (std::fabs(updated.glassOpacity - m_config.glassOpacity) > 0.005f) ||
                              (updated.dockTheme != m_config.dockTheme) ||
                              (updated.indicatorStyle != m_config.indicatorStyle);
    const bool suiteChanged = (updated.stageManagerEnabled != m_config.stageManagerEnabled) ||
                              (updated.stageManagerAutoHide != m_config.stageManagerAutoHide) ||
                              (updated.stageManagerMaxGroups != m_config.stageManagerMaxGroups) ||
                              (updated.macWindowTrafficLights != m_config.macWindowTrafficLights) ||
                              (updated.dynamicIslandEnabled != m_config.dynamicIslandEnabled) ||
                              (updated.islandStyle != m_config.islandStyle) ||
                              (updated.islandNotifications != m_config.islandNotifications) ||
                              (updated.suppressNativeToast != m_config.suppressNativeToast) ||
                              (updated.replaceAltTabWithStage != m_config.replaceAltTabWithStage) ||
                              (updated.stageSwitcherHotkey != m_config.stageSwitcherHotkey) ||
                              (updated.launchpadHotkey != m_config.launchpadHotkey) ||
                              (updated.spotlightHotkey != m_config.spotlightHotkey) ||
                              (updated.menuBarEnabled != m_config.menuBarEnabled) ||
                              (updated.menuBarReserveTop != m_config.menuBarReserveTop) ||
                              (updated.desktopWidgetsEnabled != m_config.desktopWidgetsEnabled) ||
                              (updated.weatherCity != m_config.weatherCity) ||
                              WidgetsChanged(updated.widgets, m_config.widgets) ||
                              (updated.enableGlobalHotkeys != m_config.enableGlobalHotkeys) ||
                              (updated.enableHotCorners != m_config.enableHotCorners);

    if (structuralChanged) {
        m_config = updated;
        if (persist) m_config.Save();
        ReloadConfig(m_config);
        return;
    }

    m_config = updated;
    if (plateChanged) {
        UpdateMonitorMetrics(m_monitor);
        RebuildPlate();
        const int musicIdx = FindMusicIndex();
        if (musicIdx >= 0) RenderMusicSlotSurface(*m_items[musicIdx], m_mediaSession.Snapshot());
        if (m_config.taskbarMode == L"appbar") ApplyTaskbarMode();
    }
    if (taskbarChanged) ApplyTaskbarMode();
    if (suiteChanged) ApplySuiteModules();
    else if (launchpadOpacityChanged) m_desktopWidgets.SetLaunchpadOpacity(m_config.launchpadOpacity);
    if (unpinnedChanged) SyncRunningApps();
    if (hideChanged) CheckOcclusion();
    if (persist) m_config.Save();
    Wake();
}

IconBitmap DockWindow::ExtractItemIcon(const DockItemConfig& cfg, int extractPx) {
    if (!cfg.customIcon.empty()) {
        if (IconBitmap custom = IconExtractor::ExtractFileImage(cfg.customIcon, extractPx); !custom.Empty()) {
            return custom;
        }
    }
    if (m_config.useMacSystemIcons) {
        const bool isFolder = IsExistingDirectoryPath(cfg.target);
        if (IconBitmap macBmp = MacAppIcons::TryRenderForTarget(cfg.target, cfg.name, extractPx, isFolder);
            !macBmp.Empty()) {
            return macBmp;
        }
    }
    return IconExtractor::Extract(cfg.target, extractPx);
}

std::unique_ptr<DockWindow::ItemEntry> DockWindow::CreateIconEntry(DockSlotKind kind,
                                                                   const DockItemConfig& cfg,
                                                                   IconBitmap bmp) {
    const auto& c = m_comp.GetCompositor();
    auto entry = std::make_unique<ItemEntry>();
    entry->kind = kind;
    entry->config = cfg;
    if (kind == DockSlotKind::Pinned) {
        entry->identity = AppResolver::ResolveConfigTarget(cfg.target, cfg.name);
    }
    entry->bitmap = std::move(bmp);

    entry->visual = c.CreateSpriteVisual();
    entry->brush = c.CreateSurfaceBrush();
    entry->brush.Stretch(wuc::CompositionStretch::Fill);
    entry->brush.BitmapInterpolationMode(wuc::CompositionBitmapInterpolationMode::Linear);
    entry->visual.Brush(entry->brush);
    UploadItemSurface(*entry);

    entry->indicatorVisual = c.CreateSpriteVisual();
    entry->indicatorVisual.Brush(m_effects.IndicatorBrush());
    entry->indicatorVisual.Size(
        {m_effects.IndicatorWidthDip() * m_dpiScale, m_effects.IndicatorHeightDip() * m_dpiScale});
    entry->indicatorVisual.Opacity(0.0f);
    entry->indicatorVisual.IsVisible(false);
    return entry;
}

std::unique_ptr<DockWindow::ItemEntry> DockWindow::CreateSeparatorEntry() {
    const auto& c = m_comp.GetCompositor();
    auto entry = std::make_unique<ItemEntry>();
    entry->kind = DockSlotKind::Separator;
    entry->visual = c.CreateSpriteVisual();
    entry->separatorBrush = c.CreateColorBrush(m_theme.separator.ToWinRT());
    entry->visual.Brush(entry->separatorBrush);
    return entry;
}

void DockWindow::EnsureSeparator() {
    bool hasLeft = false;
    bool hasRight = false;
    int sepIdx = -1;
    size_t firstRightIdx = m_items.size();

    for (size_t i = 0; i < m_items.size(); ++i) {
        const auto k = m_items[i]->kind;
        if (k == DockSlotKind::Launchpad || k == DockSlotKind::Pinned) {
            hasLeft = true;
        } else if (k == DockSlotKind::Separator) {
            sepIdx = static_cast<int>(i);
        } else {
            hasRight = true;
            if (firstRightIdx == m_items.size()) firstRightIdx = i;
        }
    }

    const bool needSep = hasLeft && hasRight;
    if (needSep && sepIdx < 0) {
        auto sep = CreateSeparatorEntry();
        m_itemsLayer.Children().InsertAtTop(sep->visual);
        m_items.insert(m_items.begin() + static_cast<ptrdiff_t>(firstRightIdx), std::move(sep));
    } else if (!needSep && sepIdx >= 0) {
        m_itemsLayer.Children().Remove(m_items[sepIdx]->visual);
        m_items.erase(m_items.begin() + sepIdx);
    }
}

void DockWindow::RenderBuiltinIconSurface(ItemEntry& item) {
    if (item.kind == DockSlotKind::Music) {
        RenderMusicSlotSurface(item, m_mediaSession.Snapshot());
        return;
    }

    const int sz = 160;
    const float fSz = static_cast<float>(sz);
    if (!item.surface) {
        item.surface = m_comp.CreateDrawingSurface(sz, sz);
    } else {
        item.surface.Resize({sz, sz});
    }

    m_comp.Draw(item.surface, sz, sz, [&](ID2D1DeviceContext* ctx) {
        const float pad = 10.0f;
        const float r = 34.0f;
        const D2D1_ROUNDED_RECT outerRR =
            D2D1::RoundedRect(D2D1::RectF(pad, pad, fSz - pad, fSz - pad), r, r);

        if (item.kind == DockSlotKind::Launchpad) {
            // macOS Sequoia 启动台 3x3 缤纷水晶网格图标
            const D2D1_GRADIENT_STOP bgStops[2] = {
                {0.0f, D2D1::ColorF(0.20f, 0.24f, 0.34f, 0.98f)},
                {1.0f, D2D1::ColorF(0.10f, 0.12f, 0.18f, 0.98f)},
            };
            winrt::com_ptr<ID2D1GradientStopCollection> col;
            ctx->CreateGradientStopCollection(bgStops, 2, col.put());
            winrt::com_ptr<ID2D1LinearGradientBrush> bg;
            ctx->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, pad),
                                                                               D2D1::Point2F(0, fSz - pad)),
                                           col.get(), bg.put());
            winrt::com_ptr<ID2D1SolidColorBrush> border;
            ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.32f), border.put());
            ctx->FillRoundedRectangle(outerRR, bg.get());
            ctx->DrawRoundedRectangle(outerRR, border.get(), 2.5f);

            static const D2D1_COLOR_F kColors[9] = {
                D2D1::ColorF(1.0f, 0.36f, 0.38f, 1.0f), D2D1::ColorF(1.0f, 0.64f, 0.16f, 1.0f),
                D2D1::ColorF(1.0f, 0.84f, 0.18f, 1.0f), D2D1::ColorF(0.24f, 0.84f, 0.44f, 1.0f),
                D2D1::ColorF(0.12f, 0.72f, 0.96f, 1.0f), D2D1::ColorF(0.22f, 0.50f, 1.0f, 1.0f),
                D2D1::ColorF(0.68f, 0.38f, 1.0f, 1.0f), D2D1::ColorF(0.98f, 0.32f, 0.68f, 1.0f),
                D2D1::ColorF(0.86f, 0.90f, 0.96f, 1.0f),
            };
            const float cell = 28.0f;
            const float gap = 11.0f;
            const float total = cell * 3.0f + gap * 2.0f;
            const float sx = (fSz - total) * 0.5f;
            const float sy = (fSz - total) * 0.5f;
            for (int row = 0; row < 3; ++row) {
                for (int c0 = 0; c0 < 3; ++c0) {
                    winrt::com_ptr<ID2D1SolidColorBrush> tb;
                    ctx->CreateSolidColorBrush(kColors[row * 3 + c0], tb.put());
                    const float x = sx + c0 * (cell + gap);
                    const float y = sy + row * (cell + gap);
                    ctx->FillRoundedRectangle(
                        D2D1::RoundedRect(D2D1::RectF(x, y, x + cell, y + cell), 8.0f, 8.0f), tb.get());
                }
            }
        } else if (item.kind == DockSlotKind::Tray) {
            winrt::com_ptr<ID2D1SolidColorBrush> bg, border, fg, greenB;
            ctx->CreateSolidColorBrush(D2D1::ColorF(0.12f, 0.36f, 0.72f, 0.96f), bg.put());
            ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.28f), border.put());
            ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.96f), fg.put());
            ctx->CreateSolidColorBrush(D2D1::ColorF(48 / 255.0f, 209 / 255.0f, 88 / 255.0f, 1.0f), greenB.put());
            ctx->FillRoundedRectangle(outerRR, bg.get());
            ctx->DrawRoundedRectangle(outerRR, border.get(), 2.5f);

            const float sq = 32.0f;
            const float gap = 14.0f;
            const float sx = (fSz - (sq * 2.0f + gap)) * 0.5f;
            const float sy = (fSz - (sq * 2.0f + gap)) * 0.5f;
            for (int r0 = 0; r0 < 2; ++r0) {
                for (int c0 = 0; c0 < 2; ++c0) {
                    const float x = sx + c0 * (sq + gap);
                    const float y = sy + r0 * (sq + gap);
                    ctx->FillRoundedRectangle(
                        D2D1::RoundedRect(D2D1::RectF(x, y, x + sq, y + sq), 9.0f, 9.0f),
                        (r0 == 1 && c0 == 1) ? greenB.get() : fg.get());
                }
            }
        } else if (item.kind == DockSlotKind::Power) {
            winrt::com_ptr<ID2D1SolidColorBrush> bg, border, redB;
            ctx->CreateSolidColorBrush(D2D1::ColorF(0.16f, 0.14f, 0.18f, 0.96f), bg.put());
            ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 0.36f, 0.32f, 0.45f), border.put());
            ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 0.30f, 0.28f, 0.98f), redB.put());
            ctx->FillRoundedRectangle(outerRR, bg.get());
            ctx->DrawRoundedRectangle(outerRR, border.get(), 2.5f);

            const float cx = fSz * 0.5f;
            const float cy = fSz * 0.52f;
            const float rad = 36.0f;
            const int segs = 40;
            const float a0 = -mathx::kPi * 0.25f;
            const float a1 = mathx::kPi * 1.25f;
            for (int i = 0; i < segs; ++i) {
                const float t0 = a0 + (a1 - a0) * (static_cast<float>(i) / segs);
                const float t1 = a0 + (a1 - a0) * (static_cast<float>(i + 1) / segs);
                ctx->DrawLine(D2D1::Point2F(cx + std::cos(t0) * rad, cy + std::sin(t0) * rad),
                              D2D1::Point2F(cx + std::cos(t1) * rad, cy + std::sin(t1) * rad), redB.get(),
                              10.0f);
            }
            ctx->DrawLine(D2D1::Point2F(cx, cy - rad - 8.0f), D2D1::Point2F(cx, cy - 2.0f), redB.get(), 10.5f);
        }
    });
    item.brush.Surface(item.surface);
}

void DockWindow::RenderMusicSlotSurface(ItemEntry& item, const MediaSnapshot& snap) {
    const bool vertical = (DockLayout::ParseOrientation(m_config.dockPosition) != DockOrientation::Bottom);
    const float s = m_dpiScale;

    if (vertical) {
        const int sz = 160;
        if (!item.surface) item.surface = m_comp.CreateDrawingSurface(sz, sz);
        else item.surface.Resize({sz, sz});
        m_comp.Draw(item.surface, sz, sz, [&](ID2D1DeviceContext* ctx) {
            const D2D1_ROUNDED_RECT rr =
                D2D1::RoundedRect(D2D1::RectF(10.0f, 10.0f, 150.0f, 150.0f), 34.0f, 34.0f);
            bool drewArt = false;
            if (!snap.albumArt.Empty()) {
                const auto props = D2D1::BitmapProperties1(
                    D2D1_BITMAP_OPTIONS_NONE,
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
                winrt::com_ptr<ID2D1Bitmap1> bmp;
                if (SUCCEEDED(ctx->CreateBitmap(
                        D2D1::SizeU(static_cast<UINT32>(snap.albumArt.width),
                                    static_cast<UINT32>(snap.albumArt.height)),
                        snap.albumArt.bgra.data(), static_cast<UINT32>(snap.albumArt.width) * 4, props,
                        bmp.put())) &&
                    bmp) {
                    winrt::com_ptr<ID2D1BitmapBrush1> bb;
                    if (SUCCEEDED(ctx->CreateBitmapBrush(bmp.get(), bb.put())) && bb) {
                        bb->SetTransform(
                            D2D1::Matrix3x2F::Scale(140.0f / snap.albumArt.width, 140.0f / snap.albumArt.height) *
                            D2D1::Matrix3x2F::Translation(10.0f, 10.0f));
                        bb->SetInterpolationMode1(D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                        ctx->FillRoundedRectangle(rr, bb.get());
                        drewArt = true;
                    }
                }
            }
            if (!drewArt) {
                winrt::com_ptr<ID2D1SolidColorBrush> pinkB, whiteB;
                ctx->CreateSolidColorBrush(D2D1::ColorF(0.98f, 0.24f, 0.42f, 0.96f), pinkB.put());
                ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.98f), whiteB.put());
                ctx->FillRoundedRectangle(rr, pinkB.get());
                ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(62.0f, 102.0f), 14.0f, 11.0f), whiteB.get());
                ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(104.0f, 92.0f), 14.0f, 11.0f), whiteB.get());
                ctx->DrawLine(D2D1::Point2F(74.0f, 100.0f), D2D1::Point2F(74.0f, 52.0f), whiteB.get(), 8.0f);
                ctx->DrawLine(D2D1::Point2F(116.0f, 90.0f), D2D1::Point2F(116.0f, 44.0f), whiteB.get(), 8.0f);
                ctx->DrawLine(D2D1::Point2F(74.0f, 52.0f), D2D1::Point2F(116.0f, 44.0f), whiteB.get(), 11.0f);
            }
        });
        item.brush.Surface(item.surface);
        return;
    }

    const float wDip = kMusicCapsuleWidthDip;
    const float hDip = std::max(40.0f, m_config.iconSize);
    const int wPx = std::max(160, static_cast<int>(std::lround(wDip * s)));
    const int hPx = std::max(40, static_cast<int>(std::lround(hDip * s)));

    if (!m_musicTitleFmt && m_gfx.DWriteFactory()) {
        m_gfx.DWriteFactory()->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                11.5f * s, L"zh-CN", m_musicTitleFmt.put());
        if (m_musicTitleFmt) {
            m_musicTitleFmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            m_musicTitleFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            m_musicTitleFmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            winrt::com_ptr<IDWriteInlineObject> ell;
            if (SUCCEEDED(m_gfx.DWriteFactory()->CreateEllipsisTrimmingSign(m_musicTitleFmt.get(), ell.put()))) {
                m_musicTitleFmt->SetTrimming(&trim, ell.get());
            }
        }
    }
    if (!m_musicLyricFmt && m_gfx.DWriteFactory()) {
        m_gfx.DWriteFactory()->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                10.2f * s, L"zh-CN", m_musicLyricFmt.put());
        if (m_musicLyricFmt) {
            m_musicLyricFmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            m_musicLyricFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            m_musicLyricFmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            winrt::com_ptr<IDWriteInlineObject> ell;
            if (SUCCEEDED(m_gfx.DWriteFactory()->CreateEllipsisTrimmingSign(m_musicLyricFmt.get(), ell.put()))) {
                m_musicLyricFmt->SetTrimming(&trim, ell.get());
            }
        }
    }

    if (!item.surface) item.surface = m_comp.CreateDrawingSurface(wPx, hPx);
    else item.surface.Resize({wPx, hPx});

    m_comp.Draw(item.surface, wPx, hPx, [&](ID2D1DeviceContext* ctx) {
        ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        const float fw = static_cast<float>(wPx);
        const float fh = static_cast<float>(hPx);

        winrt::com_ptr<ID2D1SolidColorBrush> pillBg, pillBorder, textB, subB, pinkB, lyricB, whiteB, greenB;
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.11f) : D2D1::ColorF(0, 0, 0, 0.08f), pillBg.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.24f) : D2D1::ColorF(0, 0, 0, 0.14f), pillBorder.put());
        ctx->CreateSolidColorBrush(m_theme.tooltipText.ToD2D(), textB.put());
        D2D1_COLOR_F sc = m_theme.tooltipText.ToD2D();
        sc.a *= 0.68f;
        ctx->CreateSolidColorBrush(sc, subB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(0.98f, 0.24f, 0.42f, 0.96f), pinkB.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(1.0f, 0.48f, 0.62f, 0.98f)
                         : D2D1::ColorF(0.84f, 0.12f, 0.34f, 0.98f),
            lyricB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.98f), whiteB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(48 / 255.0f, 209 / 255.0f, 88 / 255.0f, 0.98f), greenB.put());

        const float r = std::min(15.0f * s, fh * 0.34f);
        LiquidGlass::DrawGlassPill(ctx, D2D1::RectF(1.0f, 1.0f, fw - 1.0f, fh - 1.0f), r, false, false,
                                   D2D1::ColorF(0, 0, 0, 0), m_theme.dark, s);

        const float artPad = 5.0f * s;
        const float artSz = std::max(24.0f, fh - artPad * 2.0f);
        const D2D1_RECT_F artRc = D2D1::RectF(artPad, artPad, artPad + artSz, artPad + artSz);
        const D2D1_ROUNDED_RECT artRR = D2D1::RoundedRect(artRc, 8.0f * s, 8.0f * s);
        bool drewArt = false;
        if (!snap.albumArt.Empty()) {
            const auto props = D2D1::BitmapProperties1(
                D2D1_BITMAP_OPTIONS_NONE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
            winrt::com_ptr<ID2D1Bitmap1> bmp;
            if (SUCCEEDED(ctx->CreateBitmap(
                    D2D1::SizeU(static_cast<UINT32>(snap.albumArt.width),
                                static_cast<UINT32>(snap.albumArt.height)),
                    snap.albumArt.bgra.data(), static_cast<UINT32>(snap.albumArt.width) * 4, props,
                    bmp.put())) &&
                bmp) {
                winrt::com_ptr<ID2D1BitmapBrush1> bb;
                if (SUCCEEDED(ctx->CreateBitmapBrush(bmp.get(), bb.put())) && bb) {
                    bb->SetTransform(
                        D2D1::Matrix3x2F::Scale(artSz / snap.albumArt.width, artSz / snap.albumArt.height) *
                        D2D1::Matrix3x2F::Translation(artRc.left, artRc.top));
                    bb->SetInterpolationMode1(D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                    ctx->FillRoundedRectangle(artRR, bb.get());
                    drewArt = true;
                }
            }
        }
        if (!drewArt) {
            ctx->FillRoundedRectangle(artRR, pinkB.get());
            const float cx = (artRc.left + artRc.right) * 0.5f;
            const float cy = (artRc.top + artRc.bottom) * 0.5f;
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - 4.5f * s, cy + 5.0f * s), 3.0f * s, 2.4f * s),
                             whiteB.get());
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + 4.5f * s, cy + 3.2f * s), 3.0f * s, 2.4f * s),
                             whiteB.get());
            ctx->DrawLine(D2D1::Point2F(cx - 1.8f * s, cy + 4.6f * s),
                          D2D1::Point2F(cx - 1.8f * s, cy - 6.8f * s), whiteB.get(), 1.8f * s);
            ctx->DrawLine(D2D1::Point2F(cx + 7.2f * s, cy + 2.8f * s),
                          D2D1::Point2F(cx + 7.2f * s, cy - 8.5f * s), whiteB.get(), 1.8f * s);
            ctx->DrawLine(D2D1::Point2F(cx - 1.8f * s, cy - 6.8f * s),
                          D2D1::Point2F(cx + 7.2f * s, cy - 8.5f * s), whiteB.get(), 2.8f * s);
        }

        const float tx0 = artRc.right + 8.0f * s;
        const float tx1 = fw - (snap.playing ? 18.0f : 8.0f) * s;
        const std::wstring title =
            (snap.hasSession && !snap.title.empty()) ? snap.title : L"点击打开音乐软件";
        std::wstring line2;
        if (!snap.currentLyric.empty()) {
            line2 = L"♪ " + snap.currentLyric;
        } else if (snap.hasSession && !snap.artist.empty()) {
            line2 = snap.artist;
        } else {
            line2 = L"悬停切歌 · 点击启动播放器";
        }

        if (m_musicTitleFmt) {
            ctx->DrawTextW(title.c_str(), static_cast<UINT32>(title.size()), m_musicTitleFmt.get(),
                           D2D1::RectF(tx0, 4.0f * s, tx1, fh * 0.52f), textB.get());
        }
        if (m_musicLyricFmt) {
            ctx->DrawTextW(line2.c_str(), static_cast<UINT32>(line2.size()), m_musicLyricFmt.get(),
                           D2D1::RectF(tx0, fh * 0.48f, tx1, fh - 4.0f * s),
                           snap.hasSyncedLyrics ? lyricB.get() : subB.get());
        }

        if (snap.playing) {
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(fw - 10.0f * s, fh * 0.5f), 3.2f * s, 3.2f * s),
                             greenB.get());
        }
    });
    item.brush.Surface(item.surface);
}

void DockWindow::RefreshMusicSlotIfChanged() {
    const int idx = FindMusicIndex();
    if (idx < 0) return;

    const MediaSnapshot snap = m_mediaSession.Snapshot();
    const std::wstring sig =
        std::wstring(snap.hasSession ? L"1|" : L"0|") + (snap.playing ? L"P|" : L"S|") + snap.title + L"|" +
        snap.artist + L"|" + snap.currentLyric + L"|" + (snap.hasSyncedLyrics ? L"L" : L"N");
    if (sig == m_lastMusicSig && snap.artRevision == m_lastMusicArtRev) return;

    m_lastMusicSig = sig;
    m_lastMusicArtRev = snap.artRevision;
    auto& entry = *m_items[idx];
    entry.running = snap.playing;
    entry.config.name = snap.hasSession && !snap.title.empty() ? snap.title : L"音乐与歌词";
    RenderMusicSlotSurface(entry, snap);
    Wake();
}

void DockWindow::RebuildVisuals() {
    // 重建前强制清理拖拽瞬态：WM_DISPLAYCHANGE / DPI 变更等路径不会经过 CancelDrag，
    // 若此时正处于拖拽中，旧 visual 会留在拖拽层永不更新（表现为某个图标“悬空”），
    // 且 m_draggedItem 会指向随后被清空/销毁的 ItemEntry，造成悬垂指针。
    m_dragLayer.Children().RemoveAll();
    m_draggedItem.reset();
    m_dragPhase = DragPhase::None;
    m_draggingRightModule = false;
    m_dragOriginalSlot = -1;
    m_insertGapSlot = -1;
    m_dragDetached = false;
    m_pressedIndex = -1;
    m_insertGapWidth.Snap(0.0f);

    m_itemsLayer.Children().RemoveAll();
    m_items.clear();
    m_musicTitleFmt = nullptr;
    m_musicLyricFmt = nullptr;
    m_lastMusicSig.clear();

    RebuildPlate();

    m_effects.RebuildResources(m_dpiScale, m_theme);
    m_tooltip.RebuildResources(m_dpiScale, m_theme, m_plate.HostBackdrop(), m_plate.BackdropSupported());

    const int extractPx = mathx::Clamp(
        static_cast<int>(std::ceil(m_config.iconSize * m_config.magnification * m_dpiScale)), 128, 256);

    // 1. 最左侧固定启动台图标
    if (m_config.showLaunchpadIcon) {
        DockItemConfig lpCfg{L"启动台 (全部应用)", L"macdock:launchpad", L"", L""};
        auto lp = CreateIconEntry(DockSlotKind::Launchpad, lpCfg, {});
        m_itemsLayer.Children().InsertAtTop(lp->visual);
        m_itemsLayer.Children().InsertAtTop(lp->indicatorVisual);
        m_items.push_back(std::move(lp));
    }

    // 2. 用户固定应用
    for (const auto& itemCfg : m_config.pinned) {
        auto entry = CreateIconEntry(DockSlotKind::Pinned, itemCfg, ExtractItemIcon(itemCfg, extractPx));
        m_itemsLayer.Children().InsertAtTop(entry->visual);
        m_itemsLayer.Children().InsertAtTop(entry->indicatorVisual);
        m_items.push_back(std::move(entry));
    }

    // 3. 右侧可自由拖动排序与编辑的功能模块（音乐、下载堆栈、系统托盘、电源中心、废纸篓）
    auto loadModCustomIcon = [&](const std::wstring& modId) -> IconBitmap {
        auto it = m_config.moduleCustomIcons.find(modId);
        if (it != m_config.moduleCustomIcons.end() && !it->second.empty()) {
            return IconExtractor::ExtractFileImage(it->second, extractPx);
        }
        return {};
    };

    std::vector<std::wstring> modOrder = m_config.rightModules;
    for (const wchar_t* defId : {L"music", L"downloads", L"tray", L"power", L"trash"}) {
        if (std::find(modOrder.begin(), modOrder.end(), defId) == modOrder.end()) {
            modOrder.push_back(defId);
        }
    }

    for (const auto& modId : modOrder) {
        if (modId == L"music" && m_config.showDockMusic) {
            DockItemConfig musicCfg{L"音乐与歌词", L"macdock:music", L"", L""};
            auto music = CreateIconEntry(DockSlotKind::Music, musicCfg, {});
            m_itemsLayer.Children().InsertAtTop(music->visual);
            m_itemsLayer.Children().InsertAtTop(music->indicatorVisual);
            m_items.push_back(std::move(music));
        } else if (modId == L"downloads" && m_config.showDownloadsStack) {
            std::wstring dlDir = !m_config.downloadsStackPath.empty() ? m_config.downloadsStackPath
                                                                      : Str::KnownFolder(FOLDERID_Downloads);
            if (dlDir.empty() || GetFileAttributesW(Str::ExpandEnv(dlDir).c_str()) == INVALID_FILE_ATTRIBUTES) {
                dlDir = Str::KnownFolder(FOLDERID_Downloads);
            }
            if (!dlDir.empty()) {
                const std::wstring dlName =
                    !m_config.downloadsStackName.empty() ? m_config.downloadsStackName : L"下载";
                DockItemConfig dlCfg{dlName, dlDir, L"", L""};
                IconBitmap dlBmp = loadModCustomIcon(L"downloads");
                if (dlBmp.Empty()) {
                    dlBmp = m_config.useMacSystemIcons
                                ? MacAppIcons::Render(MacSystemIconKind::DownloadsFolder, extractPx)
                                : IconExtractor::Extract(dlDir, extractPx);
                }
                auto dl = CreateIconEntry(DockSlotKind::Stack, dlCfg, std::move(dlBmp));
                m_itemsLayer.Children().InsertAtTop(dl->visual);
                m_itemsLayer.Children().InsertAtTop(dl->indicatorVisual);
                m_items.push_back(std::move(dl));
            }
        } else if (modId == L"tray" && m_config.showDockTray) {
            DockItemConfig trayCfg{L"系统托盘", L"macdock:tray", L"", L""};
            auto tray = CreateIconEntry(DockSlotKind::Tray, trayCfg, loadModCustomIcon(L"tray"));
            m_itemsLayer.Children().InsertAtTop(tray->visual);
            m_itemsLayer.Children().InsertAtTop(tray->indicatorVisual);
            m_items.push_back(std::move(tray));
        } else if (modId == L"power" && m_config.showDockPower) {
            DockItemConfig pwrCfg{L"电源中心", L"macdock:power", L"", L""};
            auto pwr = CreateIconEntry(DockSlotKind::Power, pwrCfg, loadModCustomIcon(L"power"));
            m_itemsLayer.Children().InsertAtTop(pwr->visual);
            m_itemsLayer.Children().InsertAtTop(pwr->indicatorVisual);
            m_items.push_back(std::move(pwr));
        } else if (modId == L"trash" && m_config.showRecycleBin) {
            const bool hasTrash = m_recycleBin.HasItems();
            DockItemConfig trashCfg{L"废纸篓", L"shell:RecycleBinFolder", L"", L""};
            IconBitmap trashBmp = loadModCustomIcon(L"trash");
            if (trashBmp.Empty()) {
                trashBmp = m_config.useMacSystemIcons
                               ? MacAppIcons::Render(
                                     hasTrash ? MacSystemIconKind::TrashFull : MacSystemIconKind::TrashEmpty,
                                     extractPx)
                               : IconExtractor::ExtractStock(hasTrash ? SIID_RECYCLERFULL : SIID_RECYCLER,
                                                             extractPx);
            }
            auto trash = CreateIconEntry(DockSlotKind::Trash, trashCfg, std::move(trashBmp));
            m_itemsLayer.Children().InsertAtTop(trash->visual);
            m_itemsLayer.Children().InsertAtTop(trash->indicatorVisual);
            m_items.push_back(std::move(trash));
        }
    }

    EnsureSeparator();

    const bool vertical = (DockLayout::ParseOrientation(m_config.dockPosition) != DockOrientation::Bottom);
    std::vector<DockSlotInput> inputs(m_items.size());
    for (size_t i = 0; i < m_items.size(); ++i) {
        inputs[i].kind = m_items[i]->kind;
        if (!vertical && m_items[i]->kind == DockSlotKind::Music) {
            inputs[i].customWidth = kMusicCapsuleWidthDip;
        }
    }
    m_layout = DockLayout::Compute(inputs, m_containerDipW, m_containerDipH, m_config);
    for (size_t i = 0; i < m_items.size() && i < m_layout.items.size(); ++i) {
        m_items[i]->prevLayoutX = m_layout.items[i].baseX;
        m_items[i]->hasPrevLayoutX = true;
    }
    ApplyLayout(m_layout);
    SyncInputWindowBounds(m_layout);

    CoFreeUnusedLibraries();
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
}

void DockWindow::UploadItemSurface(ItemEntry& item) {
    if (IsBuiltinProceduralSlot(item.kind) && (item.kind == DockSlotKind::Music || item.bitmap.Empty())) {
        RenderBuiltinIconSurface(item);
        return;
    }
    if (item.bitmap.Empty()) return;

    const int targetPx = mathx::Clamp(
        static_cast<int>(std::ceil(m_config.iconSize * m_config.magnification * m_dpiScale)), 64, 256);

    if (item.bitmap.width > targetPx || item.bitmap.height > targetPx) {
        if (!item.surface) {
            item.surface = m_comp.CreateDrawingSurface(targetPx, targetPx);
        } else {
            item.surface.Resize({targetPx, targetPx});
        }
        winrt::com_ptr<ID2D1Bitmap1> srcBitmap;
        const auto props = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (SUCCEEDED(m_gfx.ResourceContext()->CreateBitmap(
                D2D1::SizeU(static_cast<UINT32>(item.bitmap.width), static_cast<UINT32>(item.bitmap.height)),
                item.bitmap.bgra.data(), static_cast<UINT32>(item.bitmap.width) * 4, props, srcBitmap.put())) &&
            srcBitmap) {
            m_comp.Draw(item.surface, targetPx, targetPx, [&](ID2D1DeviceContext* ctx) {
                const D2D1_RECT_F dst{0.0f, 0.0f, static_cast<float>(targetPx), static_cast<float>(targetPx)};
                const D2D1_RECT_F src{0.0f, 0.0f, static_cast<float>(item.bitmap.width),
                                      static_cast<float>(item.bitmap.height)};
                ctx->DrawBitmap(srcBitmap.get(), &dst, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, &src);
            });
            item.brush.Surface(item.surface);
            return;
        }
    }

    if (!item.surface) {
        item.surface = m_comp.CreateDrawingSurface(item.bitmap.width, item.bitmap.height);
    } else {
        item.surface.Resize({item.bitmap.width, item.bitmap.height});
    }
    m_comp.Upload(item.surface, item.bitmap.width, item.bitmap.height, item.bitmap.bgra.data());
    item.brush.Surface(item.surface);
}

void DockWindow::RefreshTrashIcon(bool hasItems) {
    const int extractPx = mathx::Clamp(
        static_cast<int>(std::ceil(m_config.iconSize * m_config.magnification * m_dpiScale)), 128, 256);

    for (auto& item : m_items) {
        if (item->kind == DockSlotKind::Trash) {
            item->bitmap =
                m_config.useMacSystemIcons
                    ? MacAppIcons::Render(hasItems ? MacSystemIconKind::TrashFull : MacSystemIconKind::TrashEmpty,
                                          extractPx)
                    : IconExtractor::ExtractStock(hasItems ? SIID_RECYCLERFULL : SIID_RECYCLER, extractPx);
            UploadItemSurface(*item);
            Wake();
            break;
        }
    }
}

void DockWindow::SyncRunningApps() {
    m_lastSyncedBgAppsRev = m_menuBar.BackgroundAppsRevision();
    const auto& tracked = m_windowTracker.Apps();
    m_menuBar.SetActiveAppName(m_windowTracker.ForegroundAppName());
    m_stageManager.UpdateApps(tracked);
    m_trafficLights.RefreshForeground();

    if (m_config.enableMinimizeAnim) {
        if (HWND minHwnd = m_windowTracker.TakeLastMinimizedHwnd()) {
            TriggerMinimizeTrailForHwnd(minHwnd);
        }
    } else {
        m_windowTracker.TakeLastMinimizedHwnd();
    }

    std::vector<bool> claimed(tracked.size(), false);
    std::unordered_map<size_t, ItemEntry*> pinnedForTracked;
    bool changed = false;

    // 右上角菜单栏当前真实存活的后台托盘应用（exe 文件名 -> PID）。
    std::unordered_map<std::wstring, DWORD> trayPidsByName;
    for (const auto& bg : m_menuBar.BackgroundApps()) {
        if (bg.exePath.empty() || !IsProcessAlive(bg.pid)) continue;
        const std::wstring name = AppResolver::NormalizeLower(
            std::filesystem::path(bg.exePath).filename().wstring());
        if (!name.empty()) trayPidsByName.emplace(name, bg.pid);
    }

    auto matchPinned = [&](ItemEntry& item) {
        const bool wasRunning = item.running;
        item.windows.clear();
        item.pids.clear();

        for (size_t t = 0; t < tracked.size(); ++t) {
            const auto& app = tracked[t];
            if (AppResolver::Matches(item.identity, app.exePathLower, app.aumidLower)) {
                claimed[t] = true;
                pinnedForTracked[t] = &item;
                item.windows.insert(item.windows.end(), app.windows.begin(), app.windows.end());
                for (DWORD pid : app.pids) {
                    if (std::find(item.pids.begin(), item.pids.end(), pid) == item.pids.end()) {
                        item.pids.push_back(pid);
                    }
                }
            }
        }

        const bool wasTrayResident = item.trayResident;
        const DWORD wasTrayPid = item.trayPid;
        item.running = !item.windows.empty();
        item.trayResident = false;
        item.trayPid = 0;

        // 固定应用已经完全隐藏到系统托盘（无任何可见/最小化窗口）时，
        // 保持左侧图标隐藏，只在右上角菜单栏展示；Dock 右侧也不重复生成。
        if (!item.running && m_config.pinnedAppsMoveToRight && !item.identity.exeNameLower.empty()) {
            if (auto it = trayPidsByName.find(item.identity.exeNameLower); it != trayPidsByName.end()) {
                item.trayResident = true;
                item.trayPid = it->second;
            }
            // 后台列表刷新有间隔；上一轮已判定为托盘驻留且进程仍存活时保持隐藏，
            // 避免菜单栏列表短暂为空导致左侧图标闪烁。
            if (!item.trayResident && wasTrayResident && IsProcessAlive(wasTrayPid)) {
                item.trayResident = true;
                item.trayPid = wasTrayPid;
            }
            if (item.trayResident) item.running = true;
        }

        if (!wasRunning && item.running) {
            if (item.bouncesRemaining > 1) item.bouncesRemaining = 1;
            changed = true;
        } else if (wasRunning != item.running) {
            changed = true;
        }
    };

    for (auto& item : m_items) {
        if (item->kind == DockSlotKind::Pinned) matchPinned(*item);
    }
    if (m_draggedItem && m_draggedItem->kind == DockSlotKind::Pinned) {
        matchPinned(*m_draggedItem);
    }

    // 右侧运行应用区（Recent）。
    // pinnedAppsMoveToRight 开启时，左侧固定应用运行后也在这里展示（左侧同步隐藏），
    // 从而保证同一个应用在 Dock 中只出现一次。
    auto isHiddenToTray = [&](const TrackedApp& app, bool pinned) {
        if (!m_config.pinnedAppsMoveToRight) return false;
        if (pinned || trayPidsByName.empty()) return false;
        const std::wstring fileNameLower = AppResolver::NormalizeLower(
            std::filesystem::path(app.exePath).filename().wstring());
        if (fileNameLower.empty() || trayPidsByName.find(fileNameLower) == trayPidsByName.end()) {
            return false;
        }
        // 只要还有任意一个非最小化窗口，就说明应用仍在桌面使用，保留在 Dock；
        // 全部窗口最小化（典型“关闭到托盘”）时只在右上角菜单栏展示。
        for (const auto& w : app.windows) {
            if (!w.minimized) return false;
        }
        return !app.windows.empty();
    };

    std::unordered_map<std::wstring, const TrackedApp*> activeUnpinned;
    std::vector<size_t> orderedUnpinned;
    if (m_config.showRunningUnpinned || m_config.pinnedAppsMoveToRight) {
        constexpr size_t kMaxRecent = 16;
        auto addTracked = [&](size_t t, bool pinned, bool enforceCap) {
            if (enforceCap && orderedUnpinned.size() >= kMaxRecent) return;
            if (isHiddenToTray(tracked[t], pinned)) return;
            if (activeUnpinned.emplace(tracked[t].key, &tracked[t]).second) {
                orderedUnpinned.push_back(t);
            }
        };

        // 固定应用优先且不受上限截断，避免运行应用过多时固定项完全消失。
        if (m_config.pinnedAppsMoveToRight) {
            for (size_t t = 0; t < tracked.size(); ++t) {
                if (claimed[t]) addTracked(t, true, false);
            }
        }
        if (m_config.showRunningUnpinned) {
            for (size_t t = 0; t < tracked.size() && orderedUnpinned.size() < kMaxRecent; ++t) {
                if (!claimed[t]) addTracked(t, false, true);
            }
        }
    }

    std::unordered_set<std::wstring> existingKeys;
    for (size_t i = m_items.size(); i > 0; --i) {
        auto& item = m_items[i - 1];
        if (item->kind != DockSlotKind::Recent) continue;

        auto it = activeUnpinned.find(item->recentKey);
        if (it == activeUnpinned.end()) {
            m_itemsLayer.Children().Remove(item->visual);
            m_itemsLayer.Children().Remove(item->indicatorVisual);
            m_items.erase(m_items.begin() + static_cast<ptrdiff_t>(i - 1));
            changed = true;
        } else {
            item->windows = it->second->windows;
            item->pids = it->second->pids;
            item->running = true;
            existingKeys.insert(item->recentKey);
        }
    }

    const int extractPx = mathx::Clamp(
        static_cast<int>(std::ceil(m_config.iconSize * m_config.magnification * m_dpiScale)), 128, 256);

    for (size_t trackedIndex : orderedUnpinned) {
        const TrackedApp* app = &tracked[trackedIndex];
        if (existingKeys.count(app->key) > 0) continue;

        const ItemEntry* pinnedItem = nullptr;
        if (auto it = pinnedForTracked.find(trackedIndex); it != pinnedForTracked.end()) {
            pinnedItem = it->second;
        }

        // 固定应用运行时沿用左侧的配置与图标，保证移入右侧后外观完全一致。
        DockItemConfig cfg;
        if (pinnedItem) {
            cfg = pinnedItem->config;
        } else {
            cfg.name = app->displayName;
            cfg.target = !app->aumid.empty() ? (L"shell:AppsFolder\\" + app->aumid) : app->exePath;
        }

        IconBitmap bmp;
        if (pinnedItem) {
            bmp = pinnedItem->bitmap;
        } else {
            if (m_config.useMacSystemIcons) {
                bmp = MacAppIcons::TryRenderForTarget(cfg.target, cfg.name, extractPx);
            }
            if (bmp.Empty()) {
                bmp = IconExtractor::ExtractForWindow(app->PrimaryHwnd(), app->exePath, app->aumid, extractPx);
            }
        }
        auto entry = CreateIconEntry(DockSlotKind::Recent, cfg, std::move(bmp));
        entry->recentKey = app->key;
        entry->identity = pinnedItem ? pinnedItem->identity
                                     : AppResolver::ResolveConfigTarget(cfg.target, cfg.name);
        entry->windows = app->windows;
        entry->pids = app->pids;
        entry->running = true;
        entry->appearance.Snap(0.05f);
        entry->indicatorOpacity.Snap(0.0f);

        m_itemsLayer.Children().InsertAtTop(entry->visual);
        m_itemsLayer.Children().InsertAtTop(entry->indicatorVisual);

        const int anchorIdx = FindRightAnchorIndex();
        if (anchorIdx >= 0) {
            m_items.insert(m_items.begin() + anchorIdx, std::move(entry));
        } else {
            m_items.push_back(std::move(entry));
        }
        changed = true;
    }

    // 右侧最小化窗口管理区。
    // pinnedAppsMoveToRight 开启后，最小化状态由应用自身的 Recent 图标表示，
    // 不再额外生成“已最小化”图标，避免同一个应用在右侧重复出现。
    std::unordered_map<HWND, std::pair<const TrackedApp*, const TrackedWindow*>> activeMinimized;
    std::vector<HWND> orderedMinimized;
    if (m_config.enableMinimizeAnim && !m_config.stageManagerEnabled && !m_config.pinnedAppsMoveToRight) {
        for (const auto& app : tracked) {
            for (const auto& w : app.windows) {
                if (w.minimized && w.hwnd && IsWindow(w.hwnd)) {
                    activeMinimized.emplace(w.hwnd, std::make_pair(&app, &w));
                    orderedMinimized.push_back(w.hwnd);
                    if (orderedMinimized.size() >= 4) break;
                }
            }
            if (orderedMinimized.size() >= 4) break;
        }
    }

    std::unordered_set<HWND> existingMin;
    for (size_t i = m_items.size(); i > 0; --i) {
        auto& item = m_items[i - 1];
        if (item->kind != DockSlotKind::Minimized) continue;
        auto it = activeMinimized.find(item->minimizedHwnd);
        if (it == activeMinimized.end()) {
            m_itemsLayer.Children().Remove(item->visual);
            m_itemsLayer.Children().Remove(item->indicatorVisual);
            m_items.erase(m_items.begin() + static_cast<ptrdiff_t>(i - 1));
            changed = true;
        } else {
            item->config.name = L"已最小化：" + it->second.second->title;
            existingMin.insert(item->minimizedHwnd);
        }
    }

    for (HWND h : orderedMinimized) {
        if (existingMin.count(h) > 0) continue;
        const auto [app, win] = activeMinimized[h];
        DockItemConfig cfg;
        cfg.name = L"已最小化：" + win->title;
        cfg.target = !app->aumid.empty() ? (L"shell:AppsFolder\\" + app->aumid) : app->exePath;
        IconBitmap bmp;
        if (m_config.useMacSystemIcons) {
            bmp = MacAppIcons::TryRenderForTarget(cfg.target, app->displayName, extractPx);
        }
        if (bmp.Empty()) {
            bmp = IconExtractor::ExtractForWindow(h, app->exePath, app->aumid, extractPx);
        }
        auto entry = CreateIconEntry(DockSlotKind::Minimized, cfg, std::move(bmp));
        entry->minimizedHwnd = h;
        entry->running = false;
        entry->appearance.Snap(0.05f);

        m_itemsLayer.Children().InsertAtTop(entry->visual);
        m_itemsLayer.Children().InsertAtTop(entry->indicatorVisual);

        const int anchorIdx = FindRightAnchorIndex();
        if (anchorIdx >= 0) {
            m_items.insert(m_items.begin() + anchorIdx, std::move(entry));
        } else {
            m_items.push_back(std::move(entry));
        }
        changed = true;
    }

    EnsureSeparator();
    if (changed) {
        m_layoutStructureChanged = true;
        Wake();
    }
}

void DockWindow::DispatchPendingNotifications() {
    if (m_fullscreenActive) return;

    SystemNotificationItem banner;
    if (m_notificationFeed.PopNewBanner(banner)) {
        // 严格互斥：当开启「灵动岛通知」且灵动岛启用时从灵动岛弹出；否则统一从右上角菜单栏正下方滑出！
        if (m_dynamicIsland.TakesOverNotifications()) {
            m_dynamicIsland.ShowNotification(banner);
        } else if (m_config.showNotificationBanners) {
            m_notificationCenter.ShowBanner(banner, m_monitor, m_dpiScale, m_theme);
        }
        m_menuBar.RefreshStatus();
    }
}

bool DockWindow::NeedsTrayResidentResync() const {
    if (m_menuBar.BackgroundAppsRevision() != m_lastSyncedBgAppsRev) return true;
    for (const auto& item : m_items) {
        if (item->kind == DockSlotKind::Pinned && item->trayResident && !IsProcessAlive(item->trayPid)) {
            return true;
        }
    }
    return false;
}

void DockWindow::PollBackgroundFeeds() {
    ++m_bgPollTick;

    // 1. 持续清扫 Windows 11 原生右下角 Toast，并每 ~1s 极速感知 wpndatabase.db(-wal) 新通知落库！
    if (m_config.suppressNativeToast && m_notificationFeed.SuppressVisibleNativeToasts()) {
        m_notificationFeed.RequestRefresh(true);
    }
    if ((m_bgPollTick % 4 == 0) && m_notificationFeed.PollWpnFileChanged()) {
        m_notificationFeed.RequestRefresh(true);
    }

    // 2. 媒体与实时同步歌词：每 2 个周期 (~0.52s) 仅读取纯内存 Snapshot（本地平滑插值进度与歌词），
    //    SMTC 数据改由 MediaSession 常驻 MTA 事件订阅驱动，不再每 0.52s 击打 explorer/NPSM！
    if ((m_config.showDockMusic || m_config.dynamicIslandEnabled) && (m_bgPollTick % 2 == 0)) {
        if (m_config.showDockMusic) RefreshMusicSlotIfChanged();
        if (m_config.dynamicIslandEnabled) m_dynamicIsland.RefreshMedia();
    }

    // 3. 轻量级前台快照缓存（仅走 <1.5ms 极速 BitBlt；全屏时跳过，同一窗口 15s 节流且空闲不回读 GPU）
    if (m_config.enableMinimizeAnim && !m_fullscreenActive && !m_genie.IsAnimating() && (m_bgPollTick % 8 == 0)) {
        if (HWND fg = m_windowTracker.ForegroundWindow()) {
            m_genie.CacheWindowSnapshot(fg);
        }
    }

    // 4. 托盘驻留状态按需核对（每 ~4.16s 检查版本号与已驻留 PID 存活，无变化时零开销跳过全量 SyncRunningApps）
    if (m_config.pinnedAppsMoveToRight && (m_bgPollTick % 16 == 0) && NeedsTrayResidentResync()) {
        SyncRunningApps();
    }

    // 5. 通知兜底轮询（每 ~31s；平时由 WinRT NotificationChanged + wpndatabase.db 文件监听即时触发）
    if (m_bgPollTick % 120 == 0) {
        m_notificationFeed.RequestRefresh(false);
    }
    DispatchPendingNotifications();
}

void DockWindow::CheckOcclusion() {
    if (!m_config.smartHide && !m_config.hideOnFullscreen) {
        if (!m_postLaunchHide && (m_occludedHide || m_fullscreenActive)) {
            m_occludedHide = false;
            m_fullscreenActive = false;
            m_revealActive = false;
            Wake();
        }
        m_menuBar.SetFullscreenHidden(false);
        return;
    }

    const int plateThick =
        static_cast<int>(std::ceil((m_config.iconSize + m_config.paddingY * 2.0f) * m_dpiScale));
    const int margin = static_cast<int>(std::ceil(m_config.bottomMargin * m_dpiScale));
    const DockOrientation ori = DockLayout::ParseOrientation(m_config.dockPosition);
    RECT dockRect{};
    if (ori == DockOrientation::Bottom) {
        const int l = m_windowLeftPx + static_cast<int>(std::floor(m_layout.plateX * m_dpiScale));
        const int r =
            m_windowLeftPx + static_cast<int>(std::ceil((m_layout.plateX + m_layout.plateWidth) * m_dpiScale));
        dockRect = {l, m_monitorBottomPx - margin - plateThick, r, m_monitorBottomPx};
    } else if (ori == DockOrientation::Left) {
        const int t = m_windowTopPx + static_cast<int>(std::floor(m_layout.plateY * m_dpiScale));
        const int b =
            m_windowTopPx + static_cast<int>(std::ceil((m_layout.plateY + m_layout.plateHeight) * m_dpiScale));
        dockRect = {m_monitorLeftPx, t, m_monitorLeftPx + margin + plateThick, b};
    } else {
        const int t = m_windowTopPx + static_cast<int>(std::floor(m_layout.plateY * m_dpiScale));
        const int b =
            m_windowTopPx + static_cast<int>(std::ceil((m_layout.plateY + m_layout.plateHeight) * m_dpiScale));
        dockRect = {m_monitorRightPx - margin - plateThick, t, m_monitorRightPx, b};
    }

    const OcclusionState st = FullscreenDetector::Detect(m_monitor, dockRect);
    const bool exitedFullscreen = m_fullscreenActive && !st.fullscreen;
    if (exitedFullscreen) {
        // 退出全屏后清除启动隐藏锁，并刷新 TOPMOST Z-order（防止独占全屏游戏退出后打乱窗口层级）
        m_postLaunchHide = false;
        if (m_renderHwnd) {
            SetWindowPos(m_renderHwnd, HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }
        if (m_inputHwnd) {
            SetWindowPos(m_inputHwnd, HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }
        m_lastInputRectPx = {};
    }

    m_taskbar.SetFullscreenPaused(st.fullscreen);
    // 顶部毛玻璃菜单栏与 Dock 共享同一套全屏检测：全屏游戏/视频时自动移出屏幕
    m_menuBar.SetFullscreenHidden(m_config.hideOnFullscreen && st.fullscreen);

    const bool wantHide = m_postLaunchHide ||
                          (m_config.hideOnFullscreen && st.fullscreen) ||
                          (m_config.smartHide && st.occluded);

    if (wantHide != m_occludedHide || st.fullscreen != m_fullscreenActive || exitedFullscreen) {
        if (st.fullscreen != m_fullscreenActive) {
            LOG(L"Dock: fullscreen state %d -> %d (occluded=%d wantHide=%d)",
                m_fullscreenActive ? 1 : 0, st.fullscreen ? 1 : 0, st.occluded ? 1 : 0,
                wantHide ? 1 : 0);
        }
        m_occludedHide = wantHide;
        m_fullscreenActive = st.fullscreen;
        if (!wantHide) {
            m_revealActive = false;
            m_revealPending = false;
            m_revealHoldSec = 0.0f;
            m_hideCooldownSec = 0.0f;
        }
        Wake();
    }
}

void DockWindow::CheckMultiMonitorFollow() {
    if (!m_config.followMouseMonitor || m_dragPhase == DragPhase::Active || m_contextMenu.IsVisible()) {
        return;
    }
    POINT pt{};
    if (!GetCursorPos(&pt)) return;
    HMONITOR curMon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    if (curMon && curMon != m_monitor) {
        UpdateMonitorMetrics(curMon);
        RebuildPlate();
        ApplyTaskbarMode();
        ApplySuiteModules();
        Wake();
    }
}

void DockWindow::GetDockTargetScreenPointForHwnd(HWND hwnd, int& outScreenX, int& outScreenY) const {
    outScreenX = m_windowLeftPx +
                 static_cast<int>(std::lround((m_layout.plateX + m_layout.plateWidth * 0.5f) * m_dpiScale));
    outScreenY = m_windowTopPx +
                 static_cast<int>(std::lround((m_layout.plateY + m_layout.plateHeight * 0.5f) * m_dpiScale));

    if (!hwnd) return;
    for (size_t i = 0; i < m_items.size() && i < m_layout.items.size(); ++i) {
        for (const auto& w : m_items[i]->windows) {
            if (w.hwnd == hwnd) {
                outScreenX = m_windowLeftPx + static_cast<int>(std::lround(m_layout.items[i].centerX * m_dpiScale));
                outScreenY = m_windowTopPx + static_cast<int>(std::lround(m_layout.items[i].centerY * m_dpiScale));
                return;
            }
        }
    }
}

void DockWindow::MinimizeHwndToDockWithGenie(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    int dstX = 0;
    int dstY = 0;
    GetDockTargetScreenPointForHwnd(hwnd, dstX, dstY);
    if (!m_genie.MinimizeWindowWithGenie(hwnd, dstX, dstY, m_monitor)) {
        Launcher::MinimizeWindow(hwnd);
    }
}

void DockWindow::TriggerMinimizeTrailForSlot(size_t slotIndex, HWND hwnd) {
    if (!m_config.enableMinimizeAnim || slotIndex >= m_items.size() || slotIndex >= m_layout.items.size())
        return;
    const auto& l = m_layout.items[slotIndex];
    const int dstX = m_windowLeftPx + static_cast<int>(std::lround(l.centerX * m_dpiScale));
    const int dstY = m_windowTopPx + static_cast<int>(std::lround(l.centerY * m_dpiScale));

    if (!m_genie.IsAnimating() && m_genie.PlayGenieForMinimizedHwnd(hwnd, dstX, dstY, m_monitor)) {
        return;
    }

    // 修复图2半透明巨大图标重叠 Bug：不再在相邻图标上方绘制 1.55x 半透明残影，改为目标槽位轻巧轻弹一次反馈！
    if (m_config.enableBounce) {
        auto& item = *m_items[slotIndex];
        item.bouncesRemaining = 1;
        item.bounceElapsed = 0.0f;
        Wake();
    }
}

void DockWindow::TriggerMinimizeTrailForHwnd(HWND hwnd) {
    if (!hwnd || m_genie.IsAnimating()) return;
    // 台前调度自动收起非活跃窗口时，绝不触发 Genie 吸入动效！
    if (m_stageManager.WasRecentlyMinimizedByStage(hwnd)) return;

    for (size_t i = 0; i < m_items.size(); ++i) {
        for (const auto& w : m_items[i]->windows) {
            if (w.hwnd == hwnd) {
                TriggerMinimizeTrailForSlot(i, hwnd);
                return;
            }
        }
    }
    int dstX = 0;
    int dstY = 0;
    GetDockTargetScreenPointForHwnd(hwnd, dstX, dstY);
    m_genie.PlayGenieForMinimizedHwnd(hwnd, dstX, dstY, m_monitor);
}

void DockWindow::UpdateWindowPreviewHover(int hoverIdx, float dt) {
    if (!m_config.enableWindowPreview || m_dragPhase == DragPhase::Active || m_contextMenu.IsVisible() ||
        m_stackPopup.IsVisible() || m_trayPopup.IsVisible()) {
        if (m_preview.IsVisible()) m_preview.Hide();
        m_previewCandidateIdx = -1;
        m_previewShownIdx = -1;
        m_previewHoverSec = 0.0f;
        return;
    }

    const bool validRunning = (hoverIdx >= 0 && static_cast<size_t>(hoverIdx) < m_items.size() &&
                               static_cast<size_t>(hoverIdx) < m_layout.items.size() &&
                               !m_items[hoverIdx]->windows.empty());

    if (validRunning) {
        m_previewGraceSec = 0.0f;
        if (hoverIdx == m_previewShownIdx && m_preview.IsVisible()) return;
        if (hoverIdx != m_previewCandidateIdx) {
            m_previewCandidateIdx = hoverIdx;
            m_previewHoverSec = 0.0f;
        } else {
            m_previewHoverSec += dt;
            if (m_previewHoverSec >= 0.26f) {
                const auto& item = *m_items[hoverIdx];
                const auto& l = m_layout.items[hoverIdx];
                const int anchorX = m_windowLeftPx + static_cast<int>(std::lround(l.centerX * m_dpiScale));
                const int anchorY = m_windowTopPx + static_cast<int>(std::lround(l.y * m_dpiScale));
                m_tooltip.HideImmediately();
                m_musicPopup.Hide();
                m_preview.Show(item.config.name, item.windows, anchorX, anchorY, m_theme, m_dpiScale);
                m_previewShownIdx = hoverIdx;
            }
        }
    } else {
        m_previewCandidateIdx = -1;
        m_previewHoverSec = 0.0f;
        if (m_preview.IsVisible() && !m_preview.IsPointerOver()) {
            m_previewGraceSec += dt;
            if (m_previewGraceSec >= 0.22f) {
                m_preview.Hide();
                m_previewShownIdx = -1;
                m_previewGraceSec = 0.0f;
            }
        }
    }
}

void DockWindow::UpdateMusicPopupHover(int hoverIdx, float dt) {
    if (!m_config.showDockMusic || m_dragPhase == DragPhase::Active || m_contextMenu.IsVisible() ||
        m_stackPopup.IsVisible() || m_trayPopup.IsVisible()) {
        if (m_musicPopup.IsVisible()) m_musicPopup.Hide();
        m_musicHoverSec = 0.0f;
        m_musicGraceSec = 0.0f;
        return;
    }

    const bool overMusic = (hoverIdx >= 0 && static_cast<size_t>(hoverIdx) < m_items.size() &&
                            static_cast<size_t>(hoverIdx) < m_layout.items.size() &&
                            m_items[hoverIdx]->kind == DockSlotKind::Music);

    if (overMusic) {
        m_musicGraceSec = 0.0f;
        if (m_musicPopup.IsVisible()) return;
        m_musicHoverSec += dt;
        if (m_musicHoverSec >= 0.16f) {
            const auto& l = m_layout.items[hoverIdx];
            const int anchorX = m_windowLeftPx + static_cast<int>(std::lround(l.centerX * m_dpiScale));
            const int anchorY = m_windowTopPx + static_cast<int>(std::lround(l.y * m_dpiScale));
            m_tooltip.HideImmediately();
            m_preview.Hide();
            m_musicPopup.Show(anchorX, anchorY, m_theme, m_dpiScale);
        }
    } else {
        m_musicHoverSec = 0.0f;
        if (m_musicPopup.IsVisible() && !m_musicPopup.IsPointerOver()) {
            m_musicGraceSec += dt;
            if (m_musicGraceSec >= 0.24f) {
                m_musicPopup.Hide();
                m_musicGraceSec = 0.0f;
            }
        }
    }
}

size_t DockWindow::FirstPinnedIndex() const {
    size_t idx = 0;
    while (idx < m_items.size() && m_items[idx]->kind == DockSlotKind::Launchpad) ++idx;
    return idx;
}

size_t DockWindow::PinnedCount() const {
    size_t cnt = 0;
    for (size_t i = FirstPinnedIndex(); i < m_items.size(); ++i) {
        if (m_items[i]->kind == DockSlotKind::Pinned) ++cnt;
        else break;
    }
    return cnt;
}

int DockWindow::FindRightAnchorIndex() const {
    for (size_t i = 0; i < m_items.size(); ++i) {
        if (IsRightAnchorSlot(m_items[i]->kind)) return static_cast<int>(i);
    }
    return -1;
}

int DockWindow::FindTrashIndex() const {
    for (size_t i = 0; i < m_items.size(); ++i) {
        if (m_items[i]->kind == DockSlotKind::Trash) return static_cast<int>(i);
    }
    return -1;
}

int DockWindow::FindMusicIndex() const {
    for (size_t i = 0; i < m_items.size(); ++i) {
        if (m_items[i]->kind == DockSlotKind::Music) return static_cast<int>(i);
    }
    return -1;
}

int DockWindow::FindTrayIndex() const {
    for (size_t i = 0; i < m_items.size(); ++i) {
        if (m_items[i]->kind == DockSlotKind::Tray) return static_cast<int>(i);
    }
    return -1;
}

bool DockWindow::IsHiddenForRunning(const ItemEntry& item) const {
    return m_config.pinnedAppsMoveToRight && item.kind == DockSlotKind::Pinned && item.running;
}

void DockWindow::BeginDragFrom(size_t index, float dipX, float dipY) {
    if (index >= m_items.size() || !IsDraggableSlot(m_items[index]->kind)) return;
    if (index >= m_layout.items.size()) return;

    m_tooltip.HideImmediately();
    m_preview.Hide();
    m_musicPopup.Hide();
    m_trayPopup.Hide();
    m_stackPopup.Hide();
    m_contextMenu.Hide();
    const auto& l = m_layout.items[index];

    m_draggingRightModule = IsRightAnchorSlot(m_items[index]->kind);
    m_draggedItem = std::move(m_items[index]);
    m_items.erase(m_items.begin() + static_cast<ptrdiff_t>(index));
    m_layoutStructureChanged = true;

    m_itemsLayer.Children().Remove(m_draggedItem->visual);
    m_itemsLayer.Children().Remove(m_draggedItem->indicatorVisual);
    m_draggedItem->indicatorVisual.IsVisible(false);
    m_dragLayer.Children().InsertAtTop(m_draggedItem->visual);

    m_dragOriginalSlot = static_cast<int>(index);
    m_insertGapSlot = static_cast<int>(index);
    m_dragDetached = false;
    m_dragDrawSizeDip = l.height;
    m_dragDrawWidthDip = l.width;
    m_dragDrawHeightDip = l.height;
    m_dragGrabOffsetX = dipX - l.centerX;
    m_dragGrabOffsetY = dipY - l.centerY;
    m_dragCurCenterDipX = l.centerX;
    m_dragCurCenterDipY = l.centerY;

    m_draggedItem->scale.Snap(l.scale * 1.05f);
    m_draggedItem->pressDim.Snap(1.0f);
    m_dragOpacity.Snap(0.96f);
    const bool vertical = (DockLayout::ParseOrientation(m_config.dockPosition) != DockOrientation::Bottom);
    const float slotSpan = (m_draggedItem->kind == DockSlotKind::Music && !vertical)
                               ? kMusicCapsuleWidthDip
                               : (m_config.iconSize * l.scale);
    m_insertGapWidth.Snap(slotSpan + m_config.iconSpacing);

    m_dragPhase = DragPhase::Active;
    Wake();
}

void DockWindow::UpdateDrag(float dipX, float dipY) {
    if (m_dragPhase != DragPhase::Active || !m_draggedItem) return;

    m_dragCurCenterDipX = dipX - m_dragGrabOffsetX;
    m_dragCurCenterDipY = dipY - m_dragGrabOffsetY;

    const DockOrientation ori = DockLayout::ParseOrientation(m_config.dockPosition);
    const bool vertical = (ori != DockOrientation::Bottom);
    bool detach = false;
    if (ori == DockOrientation::Bottom) {
        detach = (m_dragCurCenterDipY < m_layout.plateY - 48.0f);
    } else if (ori == DockOrientation::Left) {
        detach = (m_dragCurCenterDipX > m_layout.plateX + m_layout.plateWidth + 48.0f);
    } else {
        detach = (m_dragCurCenterDipX < m_layout.plateX - 48.0f);
    }
    m_dragDetached = detach;

    if (detach) {
        m_insertGapWidth.target = 0.0f;
        m_dragOpacity.target = 0.72f;
        m_draggedItem->scale.target = 1.0f;
    } else {
        const float axisCoord = vertical ? m_dragCurCenterDipY : m_dragCurCenterDipX;
        if (m_draggingRightModule) {
            int firstRight = FindRightAnchorIndex();
            if (firstRight < 0) firstRight = static_cast<int>(m_items.size());
            const int maxRight = static_cast<int>(m_items.size());
            m_insertGapSlot = DockLayout::ComputeDragInsertSlotInRange(m_layout, axisCoord, firstRight, maxRight);
        } else {
            const size_t pCount = PinnedCount();
            m_insertGapSlot = DockLayout::ComputeDragInsertSlot(m_layout, axisCoord, pCount);
        }
        const float slotSpan = (m_draggedItem->kind == DockSlotKind::Music && !vertical)
                                   ? kMusicCapsuleWidthDip
                                   : m_config.iconSize;
        m_insertGapWidth.target = slotSpan + m_config.iconSpacing;
        m_dragOpacity.target = 0.96f;
        m_draggedItem->scale.target = (m_draggedItem->kind == DockSlotKind::Music && !vertical)
                                          ? 1.04f
                                          : std::max(1.12f, m_config.magnification * 0.80f);
    }
    Wake();
}

void DockWindow::FinishDrag(bool commit) {
    if (m_dragPhase != DragPhase::Active || !m_draggedItem) {
        // 状态不一致时清空拖拽层，避免任何残留 visual 留在最上层。
        m_dragLayer.Children().RemoveAll();
        m_dragPhase = DragPhase::None;
        m_draggingRightModule = false;
        m_dragOriginalSlot = -1;
        m_insertGapSlot = -1;
        m_dragDetached = false;
        m_insertGapWidth.Snap(0.0f);
        return;
    }

    const bool wasRight = m_draggingRightModule;
    if (commit && m_dragDetached) {
        const DockSlotKind removedKind = m_draggedItem->kind;
        m_effects.SpawnPuff(m_dragCurCenterDipX, m_dragCurCenterDipY, m_dragDrawSizeDip,
                            m_draggedItem->brush);
        m_dragLayer.Children().Remove(m_draggedItem->visual);
        m_draggedItem.reset();
        m_layoutStructureChanged = true;
        if (wasRight) {
            SetRightModuleVisible(removedKind, false);
        } else {
            SyncPinnedToConfig();
            EnsureSeparator();
            SyncRunningApps();
            m_settings.SyncConfig(m_config);
        }
    } else {
        int minSlot = 0;
        int maxSlot = 0;
        if (wasRight) {
            minSlot = FindRightAnchorIndex();
            if (minSlot < 0) minSlot = static_cast<int>(m_items.size());
            maxSlot = static_cast<int>(m_items.size());
        } else {
            minSlot = static_cast<int>(FirstPinnedIndex());
            maxSlot = minSlot + static_cast<int>(PinnedCount());
        }
        const int dst = commit ? std::clamp(m_insertGapSlot, minSlot, maxSlot)
                               : std::clamp(m_dragOriginalSlot, minSlot, maxSlot);

        m_dragLayer.Children().Remove(m_draggedItem->visual);
        m_itemsLayer.Children().InsertAtTop(m_draggedItem->visual);
        m_itemsLayer.Children().InsertAtTop(m_draggedItem->indicatorVisual);

        const bool vertical = (DockLayout::ParseOrientation(m_config.dockPosition) != DockOrientation::Bottom);
        m_draggedItem->prevLayoutX =
            (vertical ? m_dragCurCenterDipY : m_dragCurCenterDipX) -
            (vertical ? m_dragDrawHeightDip : m_dragDrawWidthDip) * 0.5f;
        m_draggedItem->hasPrevLayoutX = true;
        m_draggedItem->visual.Opacity(1.0f);
        m_draggedItem->pressDim.Snap(1.0f);
        m_draggedItem->scale.target = 1.0f;

        m_items.insert(m_items.begin() + dst, std::move(m_draggedItem));
        m_layoutStructureChanged = true;
        if (commit && dst != m_dragOriginalSlot) {
            if (wasRight) {
                SyncRightModulesToConfig();
            } else {
                SyncPinnedToConfig();
            }
            m_settings.SyncConfig(m_config);
        }
    }

    m_dragPhase = DragPhase::None;
    m_draggingRightModule = false;
    m_dragOriginalSlot = -1;
    m_insertGapSlot = -1;
    m_dragDetached = false;
    m_insertGapWidth.Snap(0.0f);
    Wake();
}

void DockWindow::CancelDrag() {
    if (m_dragPhase == DragPhase::Active) {
        FinishDrag(false);
    } else {
        m_dragPhase = DragPhase::None;
        m_draggingRightModule = false;
    }
    m_pressedIndex = -1;
}

void DockWindow::SyncPinnedToConfig() {
    m_config.pinned.clear();
    for (const auto& item : m_items) {
        if (item->kind == DockSlotKind::Pinned) {
            m_config.pinned.push_back(item->config);
        }
    }
    m_config.Save();
}

void DockWindow::SyncRightModulesToConfig() {
    std::vector<std::wstring> newOrder;
    for (const auto& item : m_items) {
        const std::wstring id = RightModuleIdForSlot(item->kind);
        if (!id.empty() && std::find(newOrder.begin(), newOrder.end(), id) == newOrder.end()) {
            newOrder.push_back(id);
        }
    }
    // 保留当前已隐藏模块的原有相对顺序，便于重新开启时按原位恢复
    for (const auto& oldId : m_config.rightModules) {
        if (std::find(newOrder.begin(), newOrder.end(), oldId) == newOrder.end()) {
            newOrder.push_back(oldId);
        }
    }
    for (const wchar_t* defId : {L"music", L"downloads", L"tray", L"power", L"trash"}) {
        if (std::find(newOrder.begin(), newOrder.end(), defId) == newOrder.end()) {
            newOrder.push_back(defId);
        }
    }
    m_config.rightModules = std::move(newOrder);
    m_config.Save();
}

void DockWindow::MoveRightModule(DockSlotKind kind, int delta) {
    const int firstRight = FindRightAnchorIndex();
    if (firstRight < 0) return;
    int cur = -1;
    for (int i = firstRight; i < static_cast<int>(m_items.size()); ++i) {
        if (m_items[i]->kind == kind) {
            cur = i;
            break;
        }
    }
    if (cur < 0) return;
    const int dst = std::clamp(cur + delta, firstRight, static_cast<int>(m_items.size()) - 1);
    if (dst == cur) return;
    std::swap(m_items[cur], m_items[dst]);
    m_layoutStructureChanged = true;
    SyncRightModulesToConfig();
    m_settings.SyncConfig(m_config);
    Wake();
}

void DockWindow::SetRightModuleVisible(DockSlotKind kind, bool visible) {
    switch (kind) {
        case DockSlotKind::Music: m_config.showDockMusic = visible; break;
        case DockSlotKind::Stack: m_config.showDownloadsStack = visible; break;
        case DockSlotKind::Tray: m_config.showDockTray = visible; break;
        case DockSlotKind::Power: m_config.showDockPower = visible; break;
        case DockSlotKind::Trash: m_config.showRecycleBin = visible; break;
        default: return;
    }
    m_config.Save();
    ReloadConfig(m_config);
}

void DockWindow::ChooseDownloadsStackFolder() {
    winrt::com_ptr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(dlg.put()))) ||
        !dlg) {
        return;
    }
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    dlg->SetTitle(L"选择 Dock 右侧堆栈文件夹");
    if (FAILED(dlg->Show(m_renderHwnd))) return;

    winrt::com_ptr<IShellItem> item;
    if (FAILED(dlg->GetResult(item.put())) || !item) return;
    PWSTR rawPath = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &rawPath)) || !rawPath) return;
    const std::wstring chosen(rawPath);
    CoTaskMemFree(rawPath);

    if (!chosen.empty()) {
        m_config.downloadsStackPath = chosen;
        const std::wstring folderName = std::filesystem::path(chosen).filename().wstring();
        m_config.downloadsStackName = folderName.empty() ? L"文件夹" : folderName;
        m_config.Save();
        ReloadConfig(m_config);
    }
}

void DockWindow::ChooseModuleCustomIcon(const std::wstring& moduleId) {
    if (moduleId.empty()) return;
    wchar_t fileBuf[MAX_PATH * 2]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = m_renderHwnd;
    ofn.lpstrFilter = L"图标与图片 (*.png;*.ico;*.jpg;*.bmp)\0*.png;*.ico;*.jpg;*.jpeg;*.bmp\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = ARRAYSIZE(fileBuf);
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    ofn.lpstrTitle = L"为 Dock 模块选择自定义图标";
    if (!GetOpenFileNameW(&ofn)) return;

    m_config.moduleCustomIcons[moduleId] = fileBuf;
    m_config.Save();
    ReloadConfig(m_config);
}

void DockWindow::ClearModuleCustomIcon(const std::wstring& moduleId) {
    if (m_config.moduleCustomIcons.erase(moduleId) > 0) {
        m_config.Save();
        ReloadConfig(m_config);
    }
}

void DockWindow::RegisterExternalDropTarget() {
    if (!m_inputHwnd || m_dropTarget) return;
    DropCallbacks cbs;
    cbs.onDragOver = [this](POINT pt, const std::vector<std::wstring>& paths) {
        return HandleExternalDragOver(pt, paths);
    };
    cbs.onDragLeave = [this]() { HandleExternalDragLeave(); };
    cbs.onDrop = [this](POINT pt, const std::vector<std::wstring>& paths) {
        HandleExternalDrop(pt, paths);
    };
    m_dropTarget = new DockDropTarget(std::move(cbs));
    const HRESULT hr = RegisterDragDrop(m_inputHwnd, m_dropTarget);
    if (FAILED(hr)) {
        LOG(L"RegisterDragDrop failed (0x%08X)", static_cast<unsigned>(hr));
        m_dropTarget->Release();
        m_dropTarget = nullptr;
    }
}

void DockWindow::RevokeExternalDropTarget() {
    if (m_dropTarget) {
        if (m_inputHwnd) RevokeDragDrop(m_inputHwnd);
        m_dropTarget->Release();
        m_dropTarget = nullptr;
    }
}

bool DockWindow::CanExternalDragSwitchItem(size_t index, bool hasFilePaths) const {
    if (index >= m_items.size()) return false;
    const auto& item = *m_items[index];
    if (IsHiddenForRunning(item)) return false;
    // 右侧已打开的应用（Recent，包含 pinnedAppsMoveToRight 移至右侧的已打开固定应用）及最小化窗口缩略图
    if (item.kind == DockSlotKind::Recent && !item.windows.empty()) return true;
    if (item.kind == DockSlotKind::Minimized && item.minimizedHwnd && IsWindow(item.minimizedHwnd)) {
        return true;
    }
    // 拖拽非文件对象（如文本/网页图片）时无法固定到 Dock，左侧已打开的固定应用也支持悬停切窗
    if (!hasFilePaths && item.kind == DockSlotKind::Pinned && !item.windows.empty()) return true;
    return false;
}

bool DockWindow::IsPointerInPinnedDropZone(float dipX, float dipY) const {
    const bool vertical = (DockLayout::ParseOrientation(m_config.dockPosition) != DockOrientation::Bottom);
    const float axis = vertical ? dipY : dipX;
    for (size_t i = 0; i < m_items.size() && i < m_layout.items.size(); ++i) {
        if (m_items[i]->kind == DockSlotKind::Separator) {
            const float sepCenter = vertical ? m_layout.items[i].centerY : m_layout.items[i].centerX;
            return axis <= sepCenter;
        }
    }
    // 无分割线时：仅当落在固定槽位范围内才触发插入固定
    const size_t firstPin = FirstPinnedIndex();
    const size_t pinCount = PinnedCount();
    if (pinCount == 0) return true;
    const size_t lastPin = firstPin + pinCount - 1;
    if (lastPin < m_layout.items.size()) {
        const auto& l = m_layout.items[lastPin];
        const float endEdge = (vertical ? (l.y + l.height) : (l.x + l.width)) + 16.0f;
        return axis <= endEdge;
    }
    return false;
}

std::wstring DockWindow::DragSwitchKeyForItem(size_t index) const {
    if (index >= m_items.size()) return {};
    const auto& item = *m_items[index];
    if (item.kind == DockSlotKind::Minimized && item.minimizedHwnd) {
        return L"min:" + std::to_wstring(reinterpret_cast<uintptr_t>(item.minimizedHwnd));
    }
    if (!item.recentKey.empty()) return L"recent:" + item.recentKey;
    if (!item.identity.exePathLower.empty()) return L"exe:" + item.identity.exePathLower;
    if (!item.config.target.empty()) return L"tgt:" + AppResolver::NormalizeLower(item.config.target);
    return L"idx:" + std::to_wstring(index);
}

void DockWindow::StepExternalDragHoverSwitch() {
    if (!m_extDropActive || !m_extDropOverSwitchTarget || m_extDragSwitchIdx < 0 ||
        !CanExternalDragSwitchItem(static_cast<size_t>(m_extDragSwitchIdx), m_extDropHasFilePaths)) {
        m_extDropOverSwitchTarget = false;
        m_extDragSwitchIdx = -1;
        m_extDragSwitchProgress = 0.0f;
        m_extDragHover.Reset();
        return;
    }

    const std::wstring hitKey = DragSwitchKeyForItem(static_cast<size_t>(m_extDragSwitchIdx));
    const ULONGLONG now = GetTickCount64();
    const std::wstring switchKey = m_extDragHover.Update(hitKey, now);
    if (!switchKey.empty()) {
        m_extDragSwitchProgress = 0.0f;
        ActivateDockItemForDrag(static_cast<size_t>(m_extDragSwitchIdx));
        // 屏蔽当前图标直到鼠标移到其他图标或移出 Dock，避免原地反复触发
        m_extDragHover.MarkSwitched(switchKey, now, 900);
        return;
    }
    m_extDragSwitchProgress = m_extDragHover.Progress(now);
}

void DockWindow::ActivateDockItemForDrag(size_t index) {
    if (index >= m_items.size()) return;
    auto& item = *m_items[index];

    LOG(L"Dock: drag-hover switch -> %s (kind=%d)", item.config.name.c_str(),
        static_cast<int>(item.kind));

    if (item.kind == DockSlotKind::Minimized) {
        if (item.minimizedHwnd && IsWindow(item.minimizedHwnd)) {
            Launcher::ActivateWindow(item.minimizedHwnd);
            if (GetForegroundWindow() != item.minimizedHwnd) {
                SetWindowPos(item.minimizedHwnd, HWND_TOP, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
        }
    } else if (!item.windows.empty()) {
        const bool shiftHeld = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        if (m_config.stageManagerEnabled && !item.recentKey.empty()) {
            // 台前调度开启时走拖放安全切窗通道，拖放期间暂不最小化源窗口以免中断 DoDragDrop
            m_stageManager.ActivateAppGroupForDrag(item.recentKey, shiftHeld);
        } else {
            HWND targetHwnd = nullptr;
            for (const auto& w : item.windows) {
                if (w.hwnd && IsWindow(w.hwnd)) {
                    if (!targetHwnd || (!w.minimized && IsIconic(targetHwnd))) {
                        targetHwnd = w.hwnd;
                    }
                }
            }
            if (targetHwnd) {
                Launcher::ActivateWindow(targetHwnd);
                if (GetForegroundWindow() != targetHwnd) {
                    SetWindowPos(targetHwnd, HWND_TOP, 0, 0, 0, 0,
                                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                }
            }
        }
    }

    if (m_config.enableBounce && item.bouncesRemaining == 0) {
        item.bouncesRemaining = 1;
        item.bounceElapsed = 0.0f;
    }
    Wake();
}

DWORD DockWindow::HandleExternalDragOver(POINT screenPt, const std::vector<std::wstring>& paths) {
    const bool hasFilePaths = !paths.empty();
    const float dipX = static_cast<float>(screenPt.x - m_windowLeftPx) / m_dpiScale;
    const float dipY = static_cast<float>(screenPt.y - m_windowTopPx) / m_dpiScale;
    m_pointerDipX = dipX;
    m_pointerDipY = dipY;
    m_pointerInside = true;
    m_extDropActive = true;
    m_extDropHasFilePaths = hasFilePaths;
    m_revealActive = true;
    m_postLaunchHide = false;
    m_preview.Hide();
    m_musicPopup.Hide();

    // 若 Dock 正在从智能隐藏状态滑出，先保持唤醒但不急于误触发切窗或固定间隙
    if (m_hideProgress.value >= 0.25f) {
        m_extDropOverTrash = false;
        m_extDropOverSwitchTarget = false;
        m_extDragSwitchIdx = -1;
        m_extDragSwitchProgress = 0.0f;
        m_insertGapSlot = -1;
        m_insertGapWidth.target = 0.0f;
        Wake();
        return DROPEFFECT_NONE;
    }

    const int hit = DockLayout::HitTest(m_layout, dipX, dipY);
    const int trashIdx = FindTrashIndex();
    if (hasFilePaths && trashIdx >= 0 && hit == trashIdx) {
        m_extDropOverTrash = true;
        m_extDropOverSwitchTarget = false;
        m_extDragSwitchIdx = -1;
        m_extDragSwitchProgress = 0.0f;
        m_extDragHover.Reset();
        m_insertGapSlot = -1;
        m_insertGapWidth.target = 0.0f;
        m_tooltip.HideImmediately();
        Wake();
        return DROPEFFECT_MOVE;
    }

    // 悬停在 Dock 右侧已打开的应用（或最小化窗口）上：蓄力 420ms 自动切换到对应窗口
    if (hit >= 0 && CanExternalDragSwitchItem(static_cast<size_t>(hit), hasFilePaths)) {
        m_extDropOverTrash = false;
        m_extDropOverSwitchTarget = true;
        m_extDragSwitchIdx = hit;
        m_insertGapSlot = -1;
        m_insertGapWidth.target = 0.0f;
        StepExternalDragHoverSwitch();
        Wake();
        return DROPEFFECT_NONE;
    }

    m_extDropOverTrash = false;
    m_extDropOverSwitchTarget = false;
    m_extDragSwitchIdx = -1;
    m_extDragSwitchProgress = 0.0f;
    m_extDragHover.Reset();
    m_tooltip.HideImmediately();

    if (hasFilePaths && IsPointerInPinnedDropZone(dipX, dipY)) {
        const bool vertical =
            (DockLayout::ParseOrientation(m_config.dockPosition) != DockOrientation::Bottom);
        m_insertGapSlot = DockLayout::ComputeDragInsertSlot(m_layout, vertical ? dipY : dipX, PinnedCount());
        m_insertGapWidth.target = m_config.iconSize + m_config.iconSpacing;
        Wake();
        return DROPEFFECT_COPY;
    }

    m_insertGapSlot = -1;
    m_insertGapWidth.target = 0.0f;
    Wake();
    return DROPEFFECT_NONE;
}

void DockWindow::HandleExternalDragLeave() {
    m_extDropActive = false;
    m_extDropOverTrash = false;
    m_extDropOverSwitchTarget = false;
    m_extDropHasFilePaths = false;
    m_extDragSwitchIdx = -1;
    m_extDragSwitchProgress = 0.0f;
    m_extDragHover.Reset();
    m_pointerInside = false;
    m_insertGapWidth.target = 0.0f;
    m_insertGapSlot = -1;
    m_tooltip.HideImmediately();
    Wake();
}

void DockWindow::HandleExternalDrop(POINT, const std::vector<std::wstring>& paths) {
    const bool dropToTrash = m_extDropOverTrash;
    const bool allowPinDrop = !dropToTrash && !m_extDropOverSwitchTarget && m_insertGapSlot >= 0;
    const int firstPin = static_cast<int>(FirstPinnedIndex());
    const int maxPin = firstPin + static_cast<int>(PinnedCount());
    const int insertAt = std::clamp(m_insertGapSlot, firstPin, maxPin);
    HandleExternalDragLeave();

    if (paths.empty()) return;

    if (dropToTrash) {
        Launcher::MoveFilesToRecycleBin(paths, m_renderHwnd);
        return;
    }
    if (!allowPinDrop) return;

    const int extractPx = mathx::Clamp(
        static_cast<int>(std::ceil(m_config.iconSize * m_config.magnification * m_dpiScale)), 128, 256);

    int offset = 0;
    bool added = false;
    for (const auto& p : paths) {
        if (IsTargetPinned(p)) continue;

        DockItemConfig cfg;
        cfg.name = AppResolver::FriendlyNameForPath(p);
        cfg.target = p;
        auto entry = CreateIconEntry(DockSlotKind::Pinned, cfg, ExtractItemIcon(cfg, extractPx));
        entry->appearance.Snap(0.05f);
        m_itemsLayer.Children().InsertAtTop(entry->visual);
        m_itemsLayer.Children().InsertAtTop(entry->indicatorVisual);
        m_items.insert(m_items.begin() + insertAt + offset, std::move(entry));
        ++offset;
        added = true;
    }

    if (added) {
        SyncPinnedToConfig();
        EnsureSeparator();
        SyncRunningApps();
        m_settings.SyncConfig(m_config);
        Wake();
    }
}

bool DockWindow::IsTargetPinned(const std::wstring& target) const {
    const std::wstring lower = AppResolver::NormalizeLower(target);
    for (const auto& item : m_items) {
        if (item->kind == DockSlotKind::Pinned &&
            AppResolver::NormalizeLower(item->config.target) == lower) {
            return true;
        }
    }
    return false;
}

bool DockWindow::TogglePinFromLaunchpad(const DockItemConfig& cfg) {
    const std::wstring lower = AppResolver::NormalizeLower(cfg.target);
    for (size_t i = 0; i < m_items.size(); ++i) {
        if (m_items[i]->kind == DockSlotKind::Pinned &&
            AppResolver::NormalizeLower(m_items[i]->config.target) == lower) {
            UnpinItem(i, false);
            return false;
        }
    }

    const int extractPx = mathx::Clamp(
        static_cast<int>(std::ceil(m_config.iconSize * m_config.magnification * m_dpiScale)), 128, 256);
    auto entry = CreateIconEntry(DockSlotKind::Pinned, cfg, ExtractItemIcon(cfg, extractPx));
    entry->appearance.Snap(0.05f);
    m_itemsLayer.Children().InsertAtTop(entry->visual);
    m_itemsLayer.Children().InsertAtTop(entry->indicatorVisual);

    const size_t insertPos = FirstPinnedIndex() + PinnedCount();
    m_items.insert(m_items.begin() + static_cast<ptrdiff_t>(insertPos), std::move(entry));
    SyncPinnedToConfig();
    EnsureSeparator();
    SyncRunningApps();
    m_settings.SyncConfig(m_config);
    Wake();
    return true;
}

void DockWindow::ChooseAndAddDockItem() {
    wchar_t fileBuf[MAX_PATH * 2]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = m_settings.IsVisible() ? m_settings.Hwnd() : m_renderHwnd;
    ofn.lpstrFilter =
        L"应用程序与快捷方式 (*.exe;*.lnk;*.url;*.bat)\0*.exe;*.lnk;*.url;*.bat\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = ARRAYSIZE(fileBuf);
    ofn.lpstrTitle = L"选择要添加到 MacDock 的应用或文件";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return;

    if (IsTargetPinned(fileBuf)) return;

    DockItemConfig cfg;
    cfg.name = AppResolver::FriendlyNameForPath(fileBuf);
    cfg.target = fileBuf;

    const int extractPx = mathx::Clamp(
        static_cast<int>(std::ceil(m_config.iconSize * m_config.magnification * m_dpiScale)), 128, 256);
    auto entry = CreateIconEntry(DockSlotKind::Pinned, cfg, ExtractItemIcon(cfg, extractPx));
    entry->appearance.Snap(0.05f);
    m_itemsLayer.Children().InsertAtTop(entry->visual);
    m_itemsLayer.Children().InsertAtTop(entry->indicatorVisual);

    const size_t insertPos = FirstPinnedIndex() + PinnedCount();
    m_items.insert(m_items.begin() + static_cast<ptrdiff_t>(insertPos), std::move(entry));
    SyncPinnedToConfig();
    EnsureSeparator();
    SyncRunningApps();
    m_settings.SyncConfig(m_config);
    Wake();
}

void DockWindow::OpenAssociatedMusicPlayer() {
    if (!m_mediaSession.ActivateOrLaunchPlayer(m_config.preferredMusicApp)) {
        // 若尚未安装网易云等常见播放器且未指定路径，弹出选择框引导用户绑定喜欢的音乐软件
        ChoosePreferredMusicApp();
    }
}

void DockWindow::ChoosePreferredMusicApp() {
    wchar_t fileBuf[MAX_PATH * 2]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = m_settings.IsVisible() ? m_settings.Hwnd() : m_renderHwnd;
    ofn.lpstrFilter = L"音乐播放软件 (*.exe;*.lnk)\0*.exe;*.lnk\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = ARRAYSIZE(fileBuf);
    ofn.lpstrTitle = L"选择点击 Dock 音乐图标调起的默认音乐软件（如网易云音乐 cloudmusic.exe）";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return;

    m_config.preferredMusicApp = fileBuf;
    m_config.preferredMusicAppName = AppResolver::FriendlyNameForPath(fileBuf);
    m_config.Save();
    m_settings.SyncConfig(m_config);
}

void DockWindow::ResetPreferredMusicApp() {
    m_config.preferredMusicApp.clear();
    m_config.preferredMusicAppName.clear();
    m_config.Save();
    m_settings.SyncConfig(m_config);
}

void DockWindow::PinRecentItem(size_t index) {
    if (index >= m_items.size() || m_items[index]->kind != DockSlotKind::Recent) return;

    auto item = std::move(m_items[index]);
    m_items.erase(m_items.begin() + static_cast<ptrdiff_t>(index));
    item->kind = DockSlotKind::Pinned;
    item->recentKey.clear();

    const size_t insertPos = FirstPinnedIndex() + PinnedCount();
    m_items.insert(m_items.begin() + static_cast<ptrdiff_t>(insertPos), std::move(item));
    SyncPinnedToConfig();
    EnsureSeparator();
    // 若该应用仍在运行，pinnedAppsMoveToRight 模式下需要立即在右侧生成运行中图标，
    // 否则刚固定的应用会在下一次窗口事件前从 Dock 中消失。
    SyncRunningApps();
    m_settings.SyncConfig(m_config);
    Wake();
}

void DockWindow::UnpinItem(size_t index, bool withPuff) {
    if (index >= m_items.size() || m_items[index]->kind != DockSlotKind::Pinned) return;

    if (withPuff && index < m_layout.items.size()) {
        const auto& l = m_layout.items[index];
        m_effects.SpawnPuff(l.centerX, l.centerY, l.width, m_items[index]->brush);
    }

    m_itemsLayer.Children().Remove(m_items[index]->visual);
    m_itemsLayer.Children().Remove(m_items[index]->indicatorVisual);
    m_items.erase(m_items.begin() + static_cast<ptrdiff_t>(index));
    SyncPinnedToConfig();
    EnsureSeparator();
    SyncRunningApps();
    m_settings.SyncConfig(m_config);
    Wake();
}

void DockWindow::ChooseCustomIcon(const std::wstring& pinnedTarget) {
    wchar_t fileBuf[MAX_PATH * 2]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = m_renderHwnd;
    ofn.lpstrFilter =
        L"图标与图片 (*.png;*.ico;*.jpg;*.bmp)\0*.png;*.ico;*.jpg;*.jpeg;*.bmp\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = ARRAYSIZE(fileBuf);
    ofn.lpstrTitle = L"选择自定义图标";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return;

    const int extractPx = mathx::Clamp(
        static_cast<int>(std::ceil(m_config.iconSize * m_config.magnification * m_dpiScale)), 128, 256);
    for (auto& item : m_items) {
        if (item->kind == DockSlotKind::Pinned && item->config.target == pinnedTarget) {
            item->config.customIcon = fileBuf;
            item->bitmap = ExtractItemIcon(item->config, extractPx);
            UploadItemSurface(*item);
            SyncPinnedToConfig();
            Wake();
            break;
        }
    }
}

void DockWindow::ClearCustomIcon(const std::wstring& pinnedTarget) {
    const int extractPx = mathx::Clamp(
        static_cast<int>(std::ceil(m_config.iconSize * m_config.magnification * m_dpiScale)), 128, 256);
    for (auto& item : m_items) {
        if (item->kind == DockSlotKind::Pinned && item->config.target == pinnedTarget) {
            item->config.customIcon.clear();
            item->bitmap = ExtractItemIcon(item->config, extractPx);
            UploadItemSurface(*item);
            SyncPinnedToConfig();
            Wake();
            break;
        }
    }
}

void DockWindow::ShowPowerMenu(int anchorScreenX, int anchorScreenY) {
    m_tooltip.HideImmediately();
    m_preview.Hide();
    m_musicPopup.Hide();
    m_trayPopup.Hide();

    std::vector<ContextMenuItem> menu = {
        {1, L"锁定屏幕", true, false, false, false},
        {2, L"睡眠", true, false, false, false},
        {3, L"注销当前账户…", true, false, false, false},
        ContextMenuItem::Separator(),
        {4, L"重新启动…", true, false, true, false},
        {5, L"关机…", true, false, true, false},
    };

    m_contextMenu.Show(anchorScreenX, anchorScreenY, menu, m_theme, m_dpiScale, [this](int id) {
        switch (id) {
            case 1:
                SystemAudio::LockScreen();
                break;
            case 2:
                SystemAudio::SleepSystem();
                break;
            case 3:
                if (MessageBoxW(m_renderHwnd, L"确定要注销当前 Windows 登录账户吗？", L"MacDock 电源中心",
                                MB_YESNO | MB_ICONQUESTION) == IDYES) {
                    SystemAudio::SignOutUser();
                }
                break;
            case 4:
                if (MessageBoxW(m_renderHwnd, L"确定要立即重新启动电脑吗？请先保存未保存的工作。",
                                L"MacDock 电源中心", MB_YESNO | MB_ICONWARNING) == IDYES) {
                    SystemAudio::RestartSystem();
                }
                break;
            case 5:
                if (MessageBoxW(m_renderHwnd, L"确定要立即关闭电脑吗？请先保存未保存的工作。",
                                L"MacDock 电源中心", MB_YESNO | MB_ICONWARNING) == IDYES) {
                    SystemAudio::ShutdownSystem();
                }
                break;
        }
    });
}

void DockWindow::ShowItemContextMenu(size_t index, int anchorScreenX, int anchorScreenY) {
    if (index >= m_items.size()) return;
    const auto& item = *m_items[index];
    if (item.kind == DockSlotKind::Separator) return;

    m_tooltip.HideImmediately();
    m_preview.Hide();
    m_musicPopup.Hide();

    std::vector<ContextMenuItem> menu;
    if (item.kind == DockSlotKind::Launchpad) {
        menu.push_back({kMenuCmdOpen, L"打开启动台 (搜索 / 右键卸载)", true, false, false, false});
        menu.push_back({kGlobalCmdSpotlight, L"打开 Spotlight 聚焦搜索", true, false, false, false});
        menu.push_back(ContextMenuItem::Separator());
        menu.push_back({kGlobalCmdSettings, L"启动台快捷键设置…", true, false, false, false});
        m_contextMenu.Show(anchorScreenX, anchorScreenY, menu, m_theme, m_dpiScale, [this](int id) {
            if (id == kMenuCmdOpen) ToggleLaunchpad();
            else if (id == kGlobalCmdSpotlight) ToggleSpotlight();
            else if (id == kGlobalCmdSettings) m_settings.Show(m_config, m_theme, m_dpiScale, 4);
        });
        return;
    }

    if (item.kind == DockSlotKind::Music) {
        const std::wstring playerLabel =
            L"打开音乐播放器 (" + MediaSession::DetectInstalledMusicPlayerName(m_config.preferredMusicApp) + L")";
        menu.push_back({kMenuCmdMusicOpenPlayer, playerLabel, true, false, false, false});
        menu.push_back(ContextMenuItem::Separator());
        menu.push_back({kMenuCmdMusicPlay, L"播放 / 暂停", true, false, false, false});
        menu.push_back({kMenuCmdMusicPrev, L"上一首", true, false, false, false});
        menu.push_back({kMenuCmdMusicNext, L"下一首", true, false, false, false});
        menu.push_back(ContextMenuItem::Separator());
        menu.push_back({kMenuCmdMusicChooseApp, L"选择默认音乐软件…", true, false, false, false});
        menu.push_back({kMenuCmdMoveLeft, L"向左移动位置（或直接拖拽）", true, false, false, false});
        menu.push_back({kMenuCmdMoveRight, L"向右移动位置（或直接拖拽）", true, false, false, false});
        menu.push_back({kMenuCmdHideRightMod, L"从程序坞隐藏音乐模块", true, false, true, false});
        menu.push_back({kGlobalCmdSettings, L"Dock 偏好设置…", true, false, false, false});
        m_contextMenu.Show(anchorScreenX, anchorScreenY, menu, m_theme, m_dpiScale, [this](int id) {
            if (id == kMenuCmdMusicOpenPlayer) OpenAssociatedMusicPlayer();
            else if (id == kMenuCmdMusicPlay) m_mediaSession.TogglePlayPause();
            else if (id == kMenuCmdMusicPrev) m_mediaSession.PrevTrack();
            else if (id == kMenuCmdMusicNext) m_mediaSession.NextTrack();
            else if (id == kMenuCmdMusicChooseApp) ChoosePreferredMusicApp();
            else if (id == kMenuCmdMoveLeft) MoveRightModule(DockSlotKind::Music, -1);
            else if (id == kMenuCmdMoveRight) MoveRightModule(DockSlotKind::Music, 1);
            else if (id == kMenuCmdHideRightMod) SetRightModuleVisible(DockSlotKind::Music, false);
            else if (id == kGlobalCmdSettings) m_settings.Show(m_config, m_theme, m_dpiScale, 0);
            m_mediaSession.RequestRefresh();
            RefreshMusicSlotIfChanged();
        });
        return;
    }

    if (item.kind == DockSlotKind::Tray) {
        const bool hasCustom = m_config.moduleCustomIcons.count(L"tray") > 0;
        menu.push_back({kMenuCmdOpen, L"打开后台应用与系统托盘", true, false, false, false});
        menu.push_back(ContextMenuItem::Separator());
        menu.push_back({kMenuCmdMoveLeft, L"向左移动位置（或直接拖拽）", true, false, false, false});
        menu.push_back({kMenuCmdMoveRight, L"向右移动位置（或直接拖拽）", true, false, false, false});
        menu.push_back({kMenuCmdChooseModIcon, L"更改自定义图标…", true, false, false, false});
        if (hasCustom) menu.push_back({kMenuCmdResetModIcon, L"恢复默认图标", true, false, false, false});
        menu.push_back(ContextMenuItem::Separator());
        menu.push_back({kMenuCmdHideRightMod, L"从程序坞隐藏系统托盘", true, false, true, false});
        m_contextMenu.Show(anchorScreenX, anchorScreenY, menu, m_theme, m_dpiScale,
                           [this, anchorScreenX, anchorScreenY](int id) {
                               if (id == kMenuCmdOpen) ToggleTrayPopupAt(anchorScreenX, anchorScreenY, false);
                               else if (id == kMenuCmdMoveLeft) MoveRightModule(DockSlotKind::Tray, -1);
                               else if (id == kMenuCmdMoveRight) MoveRightModule(DockSlotKind::Tray, 1);
                               else if (id == kMenuCmdChooseModIcon) ChooseModuleCustomIcon(L"tray");
                               else if (id == kMenuCmdResetModIcon) ClearModuleCustomIcon(L"tray");
                               else if (id == kMenuCmdHideRightMod) SetRightModuleVisible(DockSlotKind::Tray, false);
                           });
        return;
    }

    if (item.kind == DockSlotKind::Power) {
        const bool hasCustom = m_config.moduleCustomIcons.count(L"power") > 0;
        menu.push_back({kMenuCmdOpen, L"打开电源操作菜单…", true, false, false, false});
        menu.push_back(ContextMenuItem::Separator());
        menu.push_back({kMenuCmdMoveLeft, L"向左移动位置（或直接拖拽）", true, false, false, false});
        menu.push_back({kMenuCmdMoveRight, L"向右移动位置（或直接拖拽）", true, false, false, false});
        menu.push_back({kMenuCmdChooseModIcon, L"更改自定义图标…", true, false, false, false});
        if (hasCustom) menu.push_back({kMenuCmdResetModIcon, L"恢复默认图标", true, false, false, false});
        menu.push_back(ContextMenuItem::Separator());
        menu.push_back({kMenuCmdHideRightMod, L"从程序坞隐藏电源中心", true, false, true, false});
        m_contextMenu.Show(anchorScreenX, anchorScreenY, menu, m_theme, m_dpiScale,
                           [this, anchorScreenX, anchorScreenY](int id) {
                               if (id == kMenuCmdOpen) ShowPowerMenu(anchorScreenX, anchorScreenY);
                               else if (id == kMenuCmdMoveLeft) MoveRightModule(DockSlotKind::Power, -1);
                               else if (id == kMenuCmdMoveRight) MoveRightModule(DockSlotKind::Power, 1);
                               else if (id == kMenuCmdChooseModIcon) ChooseModuleCustomIcon(L"power");
                               else if (id == kMenuCmdResetModIcon) ClearModuleCustomIcon(L"power");
                               else if (id == kMenuCmdHideRightMod) SetRightModuleVisible(DockSlotKind::Power, false);
                           });
        return;
    }

    if (item.kind == DockSlotKind::Trash) {
        const bool hasCustom = m_config.moduleCustomIcons.count(L"trash") > 0;
        menu.push_back({kMenuCmdOpen, L"打开废纸篓", true, false, false, false});
        menu.push_back({kMenuCmdEmptyTrash, L"倾倒废纸篓", m_recycleBin.HasItems(), false, true, false});
        menu.push_back(ContextMenuItem::Separator());
        menu.push_back({kMenuCmdMoveLeft, L"向左移动位置（或直接拖拽）", true, false, false, false});
        menu.push_back({kMenuCmdMoveRight, L"向右移动位置（或直接拖拽）", true, false, false, false});
        menu.push_back({kMenuCmdChooseModIcon, L"更改自定义图标…", true, false, false, false});
        if (hasCustom) menu.push_back({kMenuCmdResetModIcon, L"恢复默认图标", true, false, false, false});
        menu.push_back(ContextMenuItem::Separator());
        menu.push_back({kMenuCmdHideRightMod, L"从程序坞隐藏废纸篓", true, false, true, false});

        m_contextMenu.Show(anchorScreenX, anchorScreenY, menu, m_theme, m_dpiScale, [this](int id) {
            if (id == kMenuCmdOpen) Launcher::LaunchAsync(L"shell:RecycleBinFolder");
            else if (id == kMenuCmdEmptyTrash) Launcher::EmptyRecycleBin(m_renderHwnd);
            else if (id == kMenuCmdMoveLeft) MoveRightModule(DockSlotKind::Trash, -1);
            else if (id == kMenuCmdMoveRight) MoveRightModule(DockSlotKind::Trash, 1);
            else if (id == kMenuCmdChooseModIcon) ChooseModuleCustomIcon(L"trash");
            else if (id == kMenuCmdResetModIcon) ClearModuleCustomIcon(L"trash");
            else if (id == kMenuCmdHideRightMod) SetRightModuleVisible(DockSlotKind::Trash, false);
        });
        return;
    }

    if (item.kind == DockSlotKind::Stack) {
        const std::wstring folder = item.config.target;
        const std::wstring title = item.config.name;
        const bool hasCustom = m_config.moduleCustomIcons.count(L"downloads") > 0;
        menu.push_back({kMenuCmdOpen, L"展开文件夹堆栈", true, false, false, false});
        menu.push_back({kMenuCmdOpenFolder, L"在资源管理器中打开", true, false, false, false});
        menu.push_back(ContextMenuItem::Separator());
        menu.push_back({kMenuCmdChooseStackFolder, L"更换堆栈目录文件夹…", true, false, false, false});
        if (!m_config.downloadsStackPath.empty()) {
            menu.push_back({kMenuCmdResetStackFolder, L"恢复默认“下载”目录", true, false, false, false});
        }
        menu.push_back({kMenuCmdMoveLeft, L"向左移动位置（或直接拖拽）", true, false, false, false});
        menu.push_back({kMenuCmdMoveRight, L"向右移动位置（或直接拖拽）", true, false, false, false});
        menu.push_back({kMenuCmdChooseModIcon, L"更改自定义图标…", true, false, false, false});
        if (hasCustom) menu.push_back({kMenuCmdResetModIcon, L"恢复默认图标", true, false, false, false});
        menu.push_back(ContextMenuItem::Separator());
        menu.push_back({kMenuCmdHideRightMod, L"从程序坞隐藏此堆栈", true, false, true, false});
        m_contextMenu.Show(anchorScreenX, anchorScreenY, menu, m_theme, m_dpiScale,
                           [this, folder, title, anchorScreenX, anchorScreenY](int id) {
                               if (id == kMenuCmdOpen) {
                                   m_stackPopup.Show(folder, title, anchorScreenX, anchorScreenY, m_theme,
                                                     m_dpiScale);
                               } else if (id == kMenuCmdOpenFolder) {
                                   Launcher::LaunchAsync(folder);
                               } else if (id == kMenuCmdChooseStackFolder) {
                                   ChooseDownloadsStackFolder();
                               } else if (id == kMenuCmdResetStackFolder) {
                                   m_config.downloadsStackPath.clear();
                                   m_config.downloadsStackName.clear();
                                   m_config.Save();
                                   ReloadConfig(m_config);
                               } else if (id == kMenuCmdMoveLeft) {
                                   MoveRightModule(DockSlotKind::Stack, -1);
                               } else if (id == kMenuCmdMoveRight) {
                                   MoveRightModule(DockSlotKind::Stack, 1);
                               } else if (id == kMenuCmdChooseModIcon) {
                                   ChooseModuleCustomIcon(L"downloads");
                               } else if (id == kMenuCmdResetModIcon) {
                                   ClearModuleCustomIcon(L"downloads");
                               } else if (id == kMenuCmdHideRightMod) {
                                   SetRightModuleVisible(DockSlotKind::Stack, false);
                               }
                           });
        return;
    }

    if (item.kind == DockSlotKind::Minimized) {
        HWND targetHwnd = item.minimizedHwnd;
        menu.push_back({kMenuCmdOpen, L"恢复窗口", true, false, false, false});
        menu.push_back({kMenuCmdCloseApp, L"关闭窗口", true, false, true, false});
        m_contextMenu.Show(anchorScreenX, anchorScreenY, menu, m_theme, m_dpiScale, [targetHwnd](int id) {
            if (id == kMenuCmdOpen) Launcher::ActivateWindow(targetHwnd);
            else if (id == kMenuCmdCloseApp && IsWindow(targetHwnd)) PostMessageW(targetHwnd, WM_CLOSE, 0, 0);
        });
        return;
    }

    const DockItemConfig cfgCopy = item.config;
    const DockSlotKind kindCopy = item.kind;
    const std::vector<TrackedWindow> winCopy = item.windows;
    const std::vector<DWORD> pidCopy = item.pids;
    const std::wstring recentKeyCopy = item.recentKey;

    // pinnedAppsMoveToRight 下，运行中的固定应用会以 Recent 形式显示在右侧。
    // 右键菜单需要识别它已经固定，避免重复创建固定项。
    int pinnedIndexForRecent = -1;
    if (kindCopy == DockSlotKind::Recent) {
        for (size_t i = 0; i < m_items.size(); ++i) {
            if (m_items[i]->kind == DockSlotKind::Pinned &&
                m_items[i]->config.target == cfgCopy.target) {
                pinnedIndexForRecent = static_cast<int>(i);
                break;
            }
        }
    }
    const wchar_t* pinToggleLabel =
        (kindCopy == DockSlotKind::Pinned) ? L"从 Dock 中移除"
        : (pinnedIndexForRecent >= 0)      ? L"从 Dock 中移除（取消固定）"
                                           : L"在 Dock 中保留";

    if (!winCopy.empty()) {
        const size_t maxWins = std::min<size_t>(winCopy.size(), 6);
        for (size_t i = 0; i < maxWins; ++i) {
            menu.push_back({kMenuCmdWindowBase + static_cast<int>(i), winCopy[i].title, true,
                            winCopy[i].foreground, false, false});
        }
        menu.push_back(ContextMenuItem::Separator());
    }

    menu.push_back({kMenuCmdOpen, winCopy.empty() ? L"打开" : L"新建窗口 / 打开", true, false, false, false});
    menu.push_back({kMenuCmdOpenLocation, L"打开文件所在位置", true, false, false, false});
    menu.push_back({kMenuCmdPinToggle, pinToggleLabel, true, false, false, false});

    if (kindCopy == DockSlotKind::Pinned) {
        menu.push_back({kMenuCmdChooseIcon, L"更改自定义图标…", true, false, false, false});
        if (!cfgCopy.customIcon.empty()) {
            menu.push_back({kMenuCmdResetIcon, L"恢复默认图标", true, false, false, false});
        }
    }

    menu.push_back(ContextMenuItem::Separator());
    menu.push_back({kMenuCmdUninstall, L"卸载此软件…", true, false, true, false});

    if (!winCopy.empty()) {
        menu.push_back({kMenuCmdCloseApp, L"关闭窗口", true, false, false, false});
        menu.push_back({kMenuCmdForceQuit, L"强制退出", !pidCopy.empty(), false, true, false});
    }

    m_contextMenu.Show(
        anchorScreenX, anchorScreenY, menu, m_theme, m_dpiScale,
        [this, cfgCopy, kindCopy, winCopy, pidCopy, recentKeyCopy, pinnedIndexForRecent](int id) {
            if (id >= kMenuCmdWindowBase &&
                id < kMenuCmdWindowBase + static_cast<int>(winCopy.size())) {
                Launcher::ActivateWindow(winCopy[id - kMenuCmdWindowBase].hwnd);
                return;
            }
            if (id == kMenuCmdOpen) {
                Launcher::LaunchAsync(cfgCopy.target, cfgCopy.args);
            } else if (id == kMenuCmdOpenLocation) {
                Launcher::OpenFileLocation(cfgCopy.target);
            } else if (id == kMenuCmdPinToggle) {
                if (kindCopy == DockSlotKind::Pinned) {
                    for (size_t i = 0; i < m_items.size(); ++i) {
                        if (m_items[i]->kind == DockSlotKind::Pinned &&
                            m_items[i]->config.target == cfgCopy.target) {
                            UnpinItem(i, true);
                            break;
                        }
                    }
                } else if (pinnedIndexForRecent >= 0 &&
                           static_cast<size_t>(pinnedIndexForRecent) < m_items.size() &&
                           m_items[pinnedIndexForRecent]->kind == DockSlotKind::Pinned) {
                    // 运行中的固定应用当前以 Recent 形式展示，右键取消固定。
                    UnpinItem(static_cast<size_t>(pinnedIndexForRecent), true);
                } else {
                    for (size_t i = 0; i < m_items.size(); ++i) {
                        if (m_items[i]->kind == DockSlotKind::Recent &&
                            m_items[i]->recentKey == recentKeyCopy) {
                            PinRecentItem(i);
                            break;
                        }
                    }
                }
            } else if (id == kMenuCmdChooseIcon) {
                ChooseCustomIcon(cfgCopy.target);
            } else if (id == kMenuCmdResetIcon) {
                ClearCustomIcon(cfgCopy.target);
            } else if (id == kMenuCmdUninstall) {
                Launcher::UninstallApp(cfgCopy.name, cfgCopy.target);
            } else if (id == kMenuCmdCloseApp) {
                std::vector<HWND> hs;
                for (const auto& w : winCopy) hs.push_back(w.hwnd);
                Launcher::CloseWindowsGracefully(hs);
            } else if (id == kMenuCmdForceQuit) {
                Launcher::ForceQuitProcesses(pidCopy);
            }
        });
}

void DockWindow::ShowGlobalContextMenu(int anchorScreenX, int anchorScreenY) {
    m_tooltip.HideImmediately();
    m_preview.Hide();
    m_musicPopup.Hide();

    const TaskbarMode mode = ParseTaskbarMode(m_config.taskbarMode);
    const bool anyRightHidden = !m_config.showDockMusic || !m_config.showDownloadsStack ||
                                !m_config.showDockTray || !m_config.showDockPower ||
                                !m_config.showRecycleBin;
    std::vector<ContextMenuItem> menu = {
        {kGlobalCmdSettings, L"偏好设置… (MacDock v3.2)", true, false, false, false},
        {kGlobalCmdAddDockItem, L"+ 添加应用或文件到 Dock…", true, false, false, false},
        {kGlobalCmdWidgets, L"桌面小组件库 (9款)…", true, m_config.desktopWidgetsEnabled, false, false},
    };
    if (anyRightHidden) {
        menu.push_back({kGlobalCmdRestoreRightMods, L"恢复右侧已隐藏的功能模块", true, false, false, false});
    }
    menu.insert(menu.end(), {
        ContextMenuItem::Separator(),
        {kGlobalCmdLaunchpad, L"启动台 (搜索 / 右键卸载)", true, false, false, false},
        {kGlobalCmdSpotlight, L"Spotlight 聚焦搜索与计算器", true, false, false, false},
        {kGlobalCmdDynamicIsland, L"顶部灵动岛 (胶囊 / 刘海屏)", true, m_config.dynamicIslandEnabled, false,
         false},
        {kGlobalCmdTrafficLights, L"全局窗口左上角红黄绿按钮", true, m_config.macWindowTrafficLights, false,
         false},
        {kGlobalCmdStageManager, L"3D 台前调度 (Stage Manager)", true, m_config.stageManagerEnabled, false,
         false},
        {kGlobalCmdMissionControl, L"调度中心 (Mission Control)", true, false, false, false},
        {kGlobalCmdControlCenter, L"液态玻璃控制中心", true, false, false, false},
        {kGlobalCmdNotifCenter, L"MacDock 通知中心", true, false, false, false},
        {kGlobalCmdDesktopIcons, L"显示桌面图标", true, SystemControl::AreDesktopIconsVisible(), false, false},
        {kGlobalCmdMenuBar, L"顶部 macOS 菜单栏", true, m_config.menuBarEnabled, false, false},
        ContextMenuItem::Separator(),
        {kGlobalCmdTaskbarKeep, L"任务栏：恢复并保留原生任务栏", true, mode == TaskbarMode::Keep, false, false},
        {kGlobalCmdTaskbarAppBar, L"任务栏：避让工作区 (AppBar)", true, mode == TaskbarMode::AppBar, false,
         false},
        {kGlobalCmdTaskbarHide, L"任务栏：彻底隐藏（禁止底部唤起）", true, mode == TaskbarMode::Hide, false,
         false},
        {kGlobalCmdSmartHide, L"Dock 智能自动隐藏", true, m_config.smartHide, false, false},
        ContextMenuItem::Separator(),
        {kGlobalCmdReload, L"重新加载配置", true, false, false, false},
        {kGlobalCmdExit, L"退出 MacDock", true, false, true, false},
    });

    m_contextMenu.Show(anchorScreenX, anchorScreenY, menu, m_theme, m_dpiScale, [this](int id) {
        switch (id) {
            case kGlobalCmdSettings:
                m_settings.Show(m_config, m_theme, m_dpiScale);
                break;
            case kGlobalCmdAddDockItem:
                ChooseAndAddDockItem();
                break;
            case kGlobalCmdRestoreRightMods:
                m_config.showDockMusic = true;
                m_config.showDownloadsStack = true;
                m_config.showDockTray = true;
                m_config.showDockPower = true;
                m_config.showRecycleBin = true;
                m_config.Save();
                ReloadConfig(m_config);
                break;
            case kGlobalCmdWidgets:
                m_settings.Show(m_config, m_theme, m_dpiScale, 3);
                break;
            case kGlobalCmdDynamicIsland:
                ToggleDynamicIsland();
                break;
            case kGlobalCmdSpotlight:
                ToggleSpotlight();
                break;
            case kGlobalCmdTrafficLights:
                ToggleWindowTrafficLights();
                break;
            case kGlobalCmdDesktopIcons:
                ToggleDesktopIcons();
                break;
            case kGlobalCmdStageManager:
                ToggleStageManager();
                break;
            case kGlobalCmdMenuBar:
                m_config.menuBarEnabled = !m_config.menuBarEnabled;
                m_config.Save();
                ApplySuiteModules();
                m_settings.SyncConfig(m_config);
                break;
            case kGlobalCmdNotifCenter:
                ToggleNotificationCenter();
                break;
            case kGlobalCmdControlCenter:
                ToggleControlCenter();
                break;
            case kGlobalCmdMissionControl:
                ToggleMissionControl();
                break;
            case kGlobalCmdLaunchpad:
                ToggleLaunchpad();
                break;
            case kGlobalCmdTaskbarKeep:
                m_config.taskbarMode = L"keep";
                m_config.Save();
                ApplyTaskbarMode();
                m_settings.SyncConfig(m_config);
                break;
            case kGlobalCmdTaskbarAppBar:
                m_config.taskbarMode = L"appbar";
                m_config.Save();
                ApplyTaskbarMode();
                m_settings.SyncConfig(m_config);
                break;
            case kGlobalCmdTaskbarHide:
                m_config.taskbarMode = L"hide";
                m_config.Save();
                ApplyTaskbarMode();
                m_settings.SyncConfig(m_config);
                break;
            case kGlobalCmdSmartHide:
                m_config.smartHide = !m_config.smartHide;
                m_config.Save();
                CheckOcclusion();
                m_settings.SyncConfig(m_config);
                Wake();
                break;
            case kGlobalCmdReload:
                ReloadConfig(DockConfig::LoadOrCreateDefault());
                break;
            case kGlobalCmdExit:
                m_notificationFeed.ConfigureNativeToastSuppression(false, nullptr, 0);
                m_trafficLights.Shutdown();
                m_hotkeys.ConfigureStageSwitcher(false, L"alt+tab");
                m_stageManager.RestoreAllManagedWindows();
                m_taskbar.RestoreAll();
                PostQuitMessage(0);
                break;
        }
    });
}

void DockWindow::ToggleControlCenter() {
    ToggleControlPanel(ControlPanelMode::Main, -1);
}

void DockWindow::ToggleControlPanel(ControlPanelMode mode, int anchorScreenX) {
    m_notificationCenter.Hide();
    m_trayPopup.Hide();
    m_spotlight.Hide();
    ControlCenterWindow::State st;
    st.stageManagerEnabled = m_config.stageManagerEnabled;
    st.smartHideEnabled = m_config.smartHide;
    st.nativeTaskbarHidden = m_taskbar.IsSystemTaskbarHidden();
    st.darkMode = m_theme.dark;
    st.windowTrafficLightsEnabled = m_config.macWindowTrafficLights;
    st.dynamicIslandEnabled = m_config.dynamicIslandEnabled;
    st.desktopWidgetsEnabled = m_config.desktopWidgetsEnabled;
    m_controlCenter.ToggleMode(mode, m_monitor, m_dpiScale, m_theme, st, anchorScreenX);
}

void DockWindow::ToggleNotificationCenter() {
    m_controlCenter.Hide();
    m_trayPopup.Hide();
    m_spotlight.Hide();
    m_notificationCenter.Toggle(m_config.quickNote, m_monitor, m_dpiScale, m_theme);
}

void DockWindow::ToggleLaunchpad() {
    m_missionControl.Hide();
    m_trayPopup.Hide();
    m_spotlight.Hide();
    m_launchpad.Toggle(m_config.pinned, m_monitor, m_dpiScale, m_theme, m_config.useMacSystemIcons);
}

void DockWindow::ToggleSpotlight() {
    m_launchpad.Hide();
    m_controlCenter.Hide();
    m_notificationCenter.Hide();
    m_trayPopup.Hide();
    m_spotlight.Toggle(m_config.pinned, m_monitor, m_dpiScale, m_theme, m_config.useMacSystemIcons);
}

void DockWindow::ToggleMissionControl() {
    m_launchpad.Hide();
    m_spotlight.Hide();
    m_windowTracker.Refresh();
    m_missionControl.Toggle(m_windowTracker.Apps(), m_monitor, m_dpiScale, m_theme);
}

void DockWindow::ToggleStageManager() {
    m_config.stageManagerEnabled = !m_config.stageManagerEnabled;
    m_config.Save();
    m_windowTracker.Refresh();
    ApplySuiteModules();
    SyncRunningApps();
    m_settings.SyncConfig(m_config);
    Wake();
}

void DockWindow::ToggleWindowTrafficLights() {
    m_config.macWindowTrafficLights = !m_config.macWindowTrafficLights;
    m_config.Save();
    m_trafficLights.SetEnabled(m_config.macWindowTrafficLights);
    m_settings.SyncConfig(m_config);
}

void DockWindow::ToggleDynamicIsland() {
    m_config.dynamicIslandEnabled = !m_config.dynamicIslandEnabled;
    m_config.Save();
    ApplySuiteModules();
    m_settings.SyncConfig(m_config);
}

void DockWindow::ToggleDesktopIcons() {
    SystemControl::ToggleDesktopIcons();
}

void DockWindow::ToggleTrayPopupAt(int anchorScreenX, int anchorScreenY, bool dropFromTop) {
    m_controlCenter.Hide();
    m_notificationCenter.Hide();
    m_spotlight.Hide();
    m_trayPopup.Toggle(anchorScreenX, anchorScreenY, dropFromTop, m_theme, m_dpiScale);
}

void DockWindow::ToggleTrayPopupAtSlot() {
    const int idx = FindTrayIndex();
    int ax = m_monitorRightPx - static_cast<int>(180.0f * m_dpiScale);
    int ay = m_monitorBottomPx - static_cast<int>(74.0f * m_dpiScale);
    if (idx >= 0 && static_cast<size_t>(idx) < m_layout.items.size()) {
        const auto& l = m_layout.items[idx];
        ax = m_windowLeftPx + static_cast<int>(std::lround(l.centerX * m_dpiScale));
        ay = m_windowTopPx + static_cast<int>(std::lround(l.y * m_dpiScale));
    }
    ToggleTrayPopupAt(ax, ay, false);
}

bool DockWindow::IsTrayAppPinned(const std::wstring& pinKey) const {
    if (pinKey.empty()) return false;
    return std::find(m_config.pinnedTrayApps.begin(), m_config.pinnedTrayApps.end(), pinKey) !=
           m_config.pinnedTrayApps.end();
}

void DockWindow::TogglePinTrayApp(const std::wstring& pinKey) {
    if (pinKey.empty()) return;
    auto it = std::find(m_config.pinnedTrayApps.begin(), m_config.pinnedTrayApps.end(), pinKey);
    if (it != m_config.pinnedTrayApps.end()) {
        m_config.pinnedTrayApps.erase(it);
    } else {
        m_config.pinnedTrayApps.push_back(pinKey);
    }
    m_config.Save();
    m_menuBar.SyncTrayPreferences(m_config.menuBarTrayCollapsed, m_config.pinnedTrayApps);
}

void DockWindow::SetTrayCollapsed(bool collapsed) {
    if (m_config.menuBarTrayCollapsed == collapsed) return;
    m_config.menuBarTrayCollapsed = collapsed;
    m_config.Save();
    m_menuBar.SyncTrayPreferences(m_config.menuBarTrayCollapsed, m_config.pinnedTrayApps);
}

void DockWindow::ToggleNativeTaskbarTemporary() {
    const bool currentlyHidden = m_taskbar.IsSystemTaskbarHidden();
    m_taskbar.SetSystemTaskbarTemporaryVisible(currentlyHidden);
}

void DockWindow::RestoreSystemTaskbarPermanent() {
    m_config.taskbarMode = L"keep";
    m_config.Save();
    ApplyTaskbarMode();
    m_settings.SyncConfig(m_config);
}

void DockWindow::HandleHotkeyAction(HotkeyAction action) {
    switch (action) {
        case HotkeyAction::Launchpad: ToggleLaunchpad(); break;
        case HotkeyAction::Spotlight: ToggleSpotlight(); break;
        case HotkeyAction::MissionControl: ToggleMissionControl(); break;
        case HotkeyAction::ToggleStageManager: ToggleStageManager(); break;
        case HotkeyAction::ControlCenter: ToggleControlCenter(); break;
        case HotkeyAction::NotificationCenter: ToggleNotificationCenter(); break;
        case HotkeyAction::ToggleTaskbar: ToggleNativeTaskbarTemporary(); break;
        case HotkeyAction::StageSwitchNext:
            m_windowTracker.Refresh();
            m_stageSwitcher.Step(m_windowTracker.Apps(), false, m_monitor, m_dpiScale, m_theme);
            break;
        case HotkeyAction::StageSwitchPrev:
            m_windowTracker.Refresh();
            m_stageSwitcher.Step(m_windowTracker.Apps(), true, m_monitor, m_dpiScale, m_theme);
            break;
        case HotkeyAction::StageSwitchCommit:
            m_stageSwitcher.Commit();
            break;
    }
}

bool DockWindow::Step(float dt) {
    if (m_comp.DeviceLost()) HandleDeviceLost();

    bool animating = false;

    // 0. 高帧率原生 VSync 驱动 Genie 神奇漏斗吸入动效（告别 WM_TIMER 卡顿掉帧！）
    animating |= m_genie.Step();

    // 防止跨窗丢捕获或 WS_EX_NOACTIVATE 导致图标长期卡在半透明拖拽/按压状态（彻底杜绝图2重叠异常！）
    if ((m_dragPhase == DragPhase::Active || m_pressedIndex >= 0) &&
        (GetAsyncKeyState(VK_LBUTTON) & 0x8000) == 0) {
        if (m_dragPhase == DragPhase::Active) {
            FinishDrag(false);
        } else {
            m_dragPhase = DragPhase::None;
        }
        m_pressedIndex = -1;
    }

    const DockOrientation ori = DockLayout::ParseOrientation(m_config.dockPosition);
    const bool vertical = (ori != DockOrientation::Bottom);

    // 1. 智能隐藏 / 触边唤出状态机
    const bool keepVisible =
        !m_occludedHide || m_revealActive || m_dragPhase == DragPhase::Active || m_extDropActive ||
        m_contextMenu.IsVisible() || m_preview.IsVisible() || m_musicPopup.IsVisible() ||
        m_trayPopup.IsVisible() || m_stackPopup.IsVisible();

    if (m_occludedHide && !m_revealActive && m_revealPending) {
        m_revealHoldSec += dt;
        const float reqSec = std::max(0.0f, m_config.hideRevealDelayMs * 0.001f);
        if (m_revealHoldSec >= reqSec) {
            m_revealActive = true;
            m_revealPending = false;
            m_revealHoldSec = 0.0f;
            // 用户已主动触边唤出 Dock，恢复常规智能隐藏行为，并确保窗口回到 TOPMOST 最顶层。
            m_postLaunchHide = false;
            if (m_renderHwnd) {
                SetWindowPos(m_renderHwnd, HWND_TOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            }
            if (m_inputHwnd) {
                SetWindowPos(m_inputHwnd, HWND_TOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            }
        } else {
            animating = true;
        }
    }

    if (m_occludedHide && m_revealActive && !m_pointerInside && m_dragPhase != DragPhase::Active &&
        !m_extDropActive && !m_contextMenu.IsVisible() && !m_preview.IsVisible() &&
        !m_musicPopup.IsVisible() && !m_trayPopup.IsVisible() && !m_stackPopup.IsVisible()) {
        m_hideCooldownSec += dt;
        if (m_hideCooldownSec >= 0.32f) {
            m_revealActive = false;
            m_hideCooldownSec = 0.0f;
        } else {
            animating = true;
        }
    } else {
        m_hideCooldownSec = 0.0f;
    }

    m_hideProgress.target = keepVisible ? 0.0f : 1.0f;
    const SpringParams hideParams = SpringParams::FromResponse(0.24f, 0.90f);
    animating |= m_hideProgress.Step(dt, hideParams, 0.002f);

    // 2. 鱼眼缩放与槽位物理
    const size_t n = m_items.size();
    const float halfAxis = (vertical ? m_containerDipH : m_containerDipW) * 0.5f;

    std::vector<DockSlotKind> kinds(n);
    std::vector<float> customWidths(n, 0.0f);
    std::vector<float> centers(n, 0.0f);
    for (size_t i = 0; i < n; ++i) {
        kinds[i] = m_items[i]->kind;
        if (!vertical && kinds[i] == DockSlotKind::Music) customWidths[i] = kMusicCapsuleWidthDip;
        if (m_layout.items.size() == n) {
            centers[i] = (vertical ? m_layout.items[i].centerY : m_layout.items[i].centerX) - halfAxis;
        }
    }
    if (m_layout.items.size() != n) {
        centers = DockLayout::ComputeRestCenters(kinds, m_config, customWidths);
    }

    // 兜底：若外部拖放期间鼠标左右键均已释放，及时清理拖放态（防极少数应用漏发 DragLeave）
    if (m_extDropActive &&
        ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) == 0) &&
        ((GetAsyncKeyState(VK_RBUTTON) & 0x8000) == 0)) {
        HandleExternalDragLeave();
    }

    const bool dockVisibleForHover = m_hideProgress.value < 0.25f;
    if (m_extDropActive && dockVisibleForHover && !m_extDropOverTrash) {
        if (!m_extDropOverSwitchTarget && m_insertGapSlot < 0) {
            const int curHit = DockLayout::HitTest(m_layout, m_pointerDipX, m_pointerDipY);
            if (curHit >= 0 && CanExternalDragSwitchItem(static_cast<size_t>(curHit), m_extDropHasFilePaths)) {
                m_extDropOverSwitchTarget = true;
                m_extDragSwitchIdx = curHit;
            }
        }
        if (m_extDropOverSwitchTarget) {
            StepExternalDragHoverSwitch();
            if (!m_extDragHover.hoverKey.empty() || GetTickCount64() < m_extDragHover.cooldownUntilMs) {
                animating = true;
            }
        }
    }
    const bool insideIcons =
        dockVisibleForHover && (m_dragPhase != DragPhase::Active) && !m_contextMenu.IsVisible() &&
        m_pointerInside && m_pointerDipY >= m_layout.interactiveTop - 16.0f &&
        m_pointerDipY <= m_layout.interactiveBottom + 16.0f &&
        m_pointerDipX >= m_layout.interactiveLeft - 16.0f &&
        m_pointerDipX <= m_layout.interactiveRight + 16.0f;

    const float pointerAxis = (vertical ? m_pointerDipY : m_pointerDipX) - halfAxis;
    auto targets = DockLayout::ComputeTargetScales(kinds, centers, pointerAxis, insideIcons, m_config);

    if (m_extDropOverTrash) {
        const int trashIdx = FindTrashIndex();
        if (trashIdx >= 0 && static_cast<size_t>(trashIdx) < targets.size()) {
            targets[trashIdx] = std::max(targets[trashIdx], std::min(1.8f, m_config.magnification));
        }
    } else if (m_extDropActive && m_extDropOverSwitchTarget && m_extDragSwitchIdx >= 0 &&
               static_cast<size_t>(m_extDragSwitchIdx) < targets.size()) {
        targets[m_extDragSwitchIdx] =
            std::max(targets[m_extDragSwitchIdx], std::min(1.8f, m_config.magnification));
    }

    const SpringParams scaleParams =
        SpringParams::FromResponse(m_config.springResponse, m_config.springDamping);
    const SpringParams pressParams = SpringParams::FromResponse(0.10f, 1.0f);
    const SpringParams shiftParams = SpringParams::FromResponse(0.18f, 0.88f);
    const SpringParams fadeParams = SpringParams::FromResponse(0.16f, 0.95f);

    std::vector<DockSlotInput> inputs(n);
    constexpr float kBouncePeriod = 0.62f;

    for (size_t i = 0; i < n; ++i) {
        auto& item = *m_items[i];
        if (item.kind == DockSlotKind::Separator) {
            inputs[i].kind = DockSlotKind::Separator;
            continue;
        }

        item.scale.target = targets[i];
        animating |= item.scale.Step(dt, scaleParams, 0.0005f);

        item.pressDim.target =
            (m_dragPhase != DragPhase::Active && static_cast<int>(i) == m_pressedIndex) ? 0.68f : 1.0f;
        animating |= item.pressDim.Step(dt, pressParams, 0.002f);

        const bool hiddenForRunning = IsHiddenForRunning(item);
        item.appearance.target = hiddenForRunning ? 0.0f : 1.0f;
        animating |= item.appearance.Step(dt, shiftParams, 0.001f);

        item.indicatorOpacity.target = (item.running && !hiddenForRunning) ? 1.0f : 0.0f;
        animating |= item.indicatorOpacity.Step(dt, fadeParams, 0.003f);

        BounceSample bounce{};
        if (item.bouncesRemaining > 0) {
            if (item.bounceElapsed < 0.0f) item.bounceElapsed = 0.0f;
            item.bounceElapsed += dt;
            if (item.bounceElapsed >= kBouncePeriod) {
                item.bounceElapsed -= kBouncePeriod;
                --item.bouncesRemaining;
            }
            if (item.bouncesRemaining > 0) {
                const float maxJump = std::max(18.0f, m_config.iconSize * 0.52f);
                bounce = DockLayout::SampleBounce(item.bounceElapsed, maxJump, kBouncePeriod);
                animating = true;
            } else {
                item.bounceElapsed = -1.0f;
            }
        }

        inputs[i].kind = item.kind;
        inputs[i].scale = std::max(0.5f, item.scale.value);
        inputs[i].appearance = item.appearance.value;
        inputs[i].shiftX = item.shiftX.value;
        const float dragLift =
            (m_extDropActive && m_extDropOverSwitchTarget && static_cast<int>(i) == m_extDragSwitchIdx)
                ? (m_extDragSwitchProgress * 8.0f)
                : 0.0f;
        inputs[i].jumpOffset = bounce.jumpY + dragLift;
        inputs[i].squashX = bounce.scaleX;
        inputs[i].squashY = bounce.scaleY;
        inputs[i].customWidth = customWidths[i];
    }

    const bool gapActive = (m_dragPhase == DragPhase::Active) ||
                           (m_extDropActive && !m_extDropOverTrash && !m_extDropOverSwitchTarget &&
                            m_insertGapSlot >= 0);
    if (gapActive || m_insertGapWidth.value > 0.05f) {
        if (!gapActive) m_insertGapWidth.target = 0.0f;
        animating |= m_insertGapWidth.Step(dt, shiftParams, 0.05f);
    }
    if (m_dragPhase == DragPhase::Active) {
        animating |= m_dragOpacity.Step(dt, fadeParams, 0.004f);
        if (m_draggedItem) {
            animating |= m_draggedItem->scale.Step(dt, scaleParams, 0.0005f);
        }
    }

    const int gapSlot = (m_insertGapWidth.value > 0.05f) ? m_insertGapSlot : -1;
    const float gapWidth = (gapSlot >= 0) ? m_insertGapWidth.value : 0.0f;

    m_layout = DockLayout::Compute(inputs, m_containerDipW, m_containerDipH, m_config, gapSlot, gapWidth);
    bool shiftChanged = false;
    const bool allowJumpSpring = m_layoutStructureChanged;
    m_layoutStructureChanged = false;
    for (size_t i = 0; i < n && i < m_layout.items.size(); ++i) {
        auto& item = *m_items[i];
        const float newBase = m_layout.items[i].baseX;
        if (allowJumpSpring && item.hasPrevLayoutX) {
            const float jump = item.prevLayoutX - newBase;
            if (std::fabs(jump) > 14.0f) {
                item.shiftX.value += jump;
                shiftChanged = true;
            }
        }
        item.prevLayoutX = newBase;
        item.hasPrevLayoutX = true;

        animating |= item.shiftX.Step(dt, shiftParams, 0.05f);
        inputs[i].shiftX = item.shiftX.value;
    }

    if (shiftChanged || n > 0) {
        m_layout = DockLayout::Compute(inputs, m_containerDipW, m_containerDipH, m_config, gapSlot, gapWidth);
    }

    ApplyLayout(m_layout);
    SyncInputWindowBounds(m_layout);

    // 3. Tooltip、音乐悬停控制卡片与运行中应用实时缩略图预览
    int hoverIdx = -1;
    if (insideIcons && !m_extDropActive) {
        hoverIdx = DockLayout::HitTest(m_layout, m_pointerDipX, m_pointerDipY);
    }
    UpdateWindowPreviewHover(hoverIdx, dt);
    UpdateMusicPopupHover(hoverIdx, dt);
    if (m_previewCandidateIdx >= 0 && !m_preview.IsVisible()) animating = true;
    if (m_preview.IsVisible() && !m_preview.IsPointerOver() && hoverIdx < 0) animating = true;
    if (m_musicHoverSec > 0.0f && !m_musicPopup.IsVisible()) animating = true;
    if (m_musicPopup.IsVisible() && !m_musicPopup.IsPointerOver() && hoverIdx < 0) animating = true;

    const bool isMusicHover = (hoverIdx >= 0 && static_cast<size_t>(hoverIdx) < m_items.size() &&
                               m_items[hoverIdx]->kind == DockSlotKind::Music);
    if (m_config.enableTooltip && m_extDropActive && m_extDropOverSwitchTarget && dockVisibleForHover &&
        m_extDragSwitchIdx >= 0 && static_cast<size_t>(m_extDragSwitchIdx) < m_items.size() &&
        static_cast<size_t>(m_extDragSwitchIdx) < m_layout.items.size()) {
        const auto& item = *m_items[m_extDragSwitchIdx];
        const auto& lay = m_layout.items[m_extDragSwitchIdx];
        const std::wstring tipText =
            (m_extDragSwitchProgress > 0.01f) ? (L"切换至 " + item.config.name) : item.config.name;
        m_tooltip.SetTarget(true, tipText, lay.centerX, lay.y, m_containerDipW, 0);
    } else if (m_config.enableTooltip && hoverIdx >= 0 && !m_preview.IsVisible() && !m_musicPopup.IsVisible() &&
        !isMusicHover && static_cast<size_t>(hoverIdx) < m_items.size() &&
        static_cast<size_t>(hoverIdx) < m_layout.items.size()) {
        const auto& item = *m_items[hoverIdx];
        const auto& lay = m_layout.items[hoverIdx];
        m_tooltip.SetTarget(true, item.config.name, lay.centerX, lay.y, m_containerDipW,
                            m_config.tooltipDelayMs);
    } else {
        m_tooltip.SetTarget(false, L"", 0.0f, 0.0f, m_containerDipW, m_config.tooltipDelayMs);
    }

    animating |= m_tooltip.Step(dt);
    animating |= m_effects.Step(dt);
    return animating;
}

void DockWindow::ApplyLayout(const DockLayoutResult& layout) {
    const float hideDistPx =
        (m_config.iconSize + m_config.paddingY * 2.0f + m_config.bottomMargin + 22.0f) * m_dpiScale;
    const float hideVal = m_hideProgress.value * hideDistPx;
    if (layout.orientation == DockOrientation::Bottom) {
        m_dockStage.Offset({0.0f, hideVal, 0.0f});
    } else if (layout.orientation == DockOrientation::Left) {
        m_dockStage.Offset({-hideVal, 0.0f, 0.0f});
    } else {
        m_dockStage.Offset({hideVal, 0.0f, 0.0f});
    }

    const float pxLeft = std::round(layout.plateX * m_dpiScale);
    const float pxTop = std::round(layout.plateY * m_dpiScale);
    const float pxRight = std::round((layout.plateX + layout.plateWidth) * m_dpiScale);
    const float pxBottom = std::round((layout.plateY + layout.plateHeight) * m_dpiScale);
    m_plate.SetBounds(pxLeft, pxTop, std::max(1.0f, pxRight - pxLeft), std::max(1.0f, pxBottom - pxTop));

    const float indHalfWPx = 0.5f * m_effects.IndicatorWidthDip() * m_dpiScale;
    const float indHalfHPx = 0.5f * m_effects.IndicatorHeightDip() * m_dpiScale;
    const bool indHidden = m_effects.IsIndicatorHidden();

    for (size_t i = 0; i < m_items.size() && i < layout.items.size(); ++i) {
        auto& item = *m_items[i];
        const auto& l = layout.items[i];
        item.visual.Offset({l.x * m_dpiScale, l.y * m_dpiScale, 0.0f});
        item.visual.Size({std::max(1.0f, l.width * m_dpiScale), std::max(1.0f, l.height * m_dpiScale)});

        if (item.kind == DockSlotKind::Separator) {
            item.visual.Opacity(1.0f);
        } else {
            item.visual.Opacity(item.pressDim.value);
            const bool hiddenForRunning = IsHiddenForRunning(item);
            // 运行中的固定应用在 appearance 收缩到 0 后彻底隐藏，避免残留在 1px 槽位上。
            item.visual.IsVisible(!hiddenForRunning || item.appearance.value > 0.01f);
            const bool showInd = !indHidden && !hiddenForRunning && (item.indicatorOpacity.value > 0.01f);
            item.indicatorVisual.IsVisible(showInd);
            if (showInd) {
                item.indicatorVisual.Opacity(mathx::Clamp(item.indicatorOpacity.value, 0.0f, 1.0f));
                item.indicatorVisual.Offset(
                    {l.indicatorX * m_dpiScale - indHalfWPx, l.indicatorY * m_dpiScale - indHalfHPx, 0.0f});
            }
        }
    }

    if (m_dragPhase == DragPhase::Active && m_draggedItem) {
        const bool vertical = (layout.orientation != DockOrientation::Bottom);
        const bool isWideMusic = (m_draggedItem->kind == DockSlotKind::Music && !vertical);
        const float drawW = isWideMusic ? (kMusicCapsuleWidthDip * m_draggedItem->scale.value)
                                        : (m_config.iconSize * m_draggedItem->scale.value);
        const float drawH = m_config.iconSize * m_draggedItem->scale.value;
        m_dragDrawWidthDip = drawW;
        m_dragDrawHeightDip = drawH;
        m_dragDrawSizeDip = drawH;
        m_draggedItem->visual.Size({drawW * m_dpiScale, drawH * m_dpiScale});
        m_draggedItem->visual.Offset({(m_dragCurCenterDipX - drawW * 0.5f) * m_dpiScale,
                                      (m_dragCurCenterDipY - drawH * 0.5f) * m_dpiScale, 0.0f});
        m_draggedItem->visual.Opacity(mathx::Clamp(m_dragOpacity.value, 0.0f, 1.0f));
    }
}

void DockWindow::SyncInputWindowBounds(const DockLayoutResult& layout) {
    LONG left = m_windowLeftPx + static_cast<LONG>(std::floor(layout.interactiveLeft * m_dpiScale));
    LONG top = m_windowTopPx + static_cast<LONG>(std::floor(layout.interactiveTop * m_dpiScale));
    LONG right = m_windowLeftPx + static_cast<LONG>(std::ceil(layout.interactiveRight * m_dpiScale));
    LONG bottom = m_windowTopPx + static_cast<LONG>(std::ceil(layout.interactiveBottom * m_dpiScale));

    if (m_hideProgress.value > 0.80f && !m_revealActive) {
        if (layout.orientation == DockOrientation::Bottom) {
            top = m_monitorBottomPx - 3;
            bottom = m_monitorBottomPx;
        } else if (layout.orientation == DockOrientation::Left) {
            left = m_monitorLeftPx;
            right = m_monitorLeftPx + 3;
        } else {
            left = m_monitorRightPx - 3;
            right = m_monitorRightPx;
        }
    }

    if (left == m_lastInputRectPx.left && top == m_lastInputRectPx.top &&
        right == m_lastInputRectPx.right && bottom == m_lastInputRectPx.bottom) {
        return;
    }
    m_lastInputRectPx = {left, top, right, bottom};
    SetWindowPos(m_inputHwnd, HWND_TOPMOST, left, top, std::max<LONG>(1, right - left),
                 std::max<LONG>(1, bottom - top), SWP_NOACTIVATE);
}

void DockWindow::BeginHideAfterLaunch() {
    m_postLaunchHide = true;
    m_occludedHide = true;
    m_revealActive = true;
    m_revealPending = false;
    m_revealHoldSec = 0.0f;
    m_hideCooldownSec = 0.0f;
    m_pointerInside = false;
    Wake();
}

void DockWindow::ApplyTheme(const Theme& theme) {
    m_theme = theme;
    m_plate.ApplyTheme(m_theme.WithGlassOpacity(m_config.glassOpacity));
    m_effects.ApplyTheme(m_theme);
    m_tooltip.ApplyTheme(m_theme);
    m_musicPopup.ApplyTheme(m_theme);
    m_settings.ApplyTheme(m_theme);
    m_menuBar.ApplyTheme(m_theme);
    m_dynamicIsland.ApplyTheme(m_theme);
    m_stageManager.ApplyTheme(m_theme);
    m_desktopWidgets.ApplyTheme(m_theme);
    const int musicIdx = FindMusicIndex();
    if (musicIdx >= 0) RenderMusicSlotSurface(*m_items[musicIdx], m_mediaSession.Snapshot());
    for (auto& item : m_items) {
        if (item->kind == DockSlotKind::Separator && item->separatorBrush) {
            item->separatorBrush.Color(m_theme.separator.ToWinRT());
        }
    }
    Wake();
}

void DockWindow::Wake() {
    if (m_onWake) m_onWake();
}

void DockWindow::CreateTrayIcon() {
    m_trayIcon.cbSize = sizeof(m_trayIcon);
    m_trayIcon.hWnd = m_renderHwnd;
    m_trayIcon.uID = kTrayId;
    m_trayIcon.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    m_trayIcon.uCallbackMessage = kTrayMessage;
    m_trayIcon.hIcon = static_cast<HICON>(LoadImageW(
        m_hInst, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
        GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
    if (!m_trayIcon.hIcon) m_trayIcon.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(m_trayIcon.szTip, L"MacDock v3.2 (爱运动的Cc) - 双击打开偏好设置");
    m_trayAdded = Shell_NotifyIconW(NIM_ADD, &m_trayIcon) != FALSE;
}

void DockWindow::RemoveTrayIcon() {
    if (m_trayAdded) {
        Shell_NotifyIconW(NIM_DELETE, &m_trayIcon);
        if (m_trayIcon.hIcon) DestroyIcon(m_trayIcon.hIcon);
        m_trayIcon.hIcon = nullptr;
        m_trayAdded = false;
    }
}

LRESULT CALLBACK DockWindow::RenderWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    DockWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<DockWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<DockWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleRenderMessage(hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK DockWindow::InputWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    DockWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<DockWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<DockWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleInputMessage(hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT DockWindow::HandleRenderMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == m_taskbar.TaskbarCreatedMessage() && msg != 0) {
        m_taskbar.HandleTaskbarCreated();
        m_menuBar.HandleTaskbarCreated();
        // Explorer 重启后重建 SMTC 与系统通知 WinRT 订阅代理，避免缓存句柄失效导致不识别音乐/通知
        m_mediaSession.ResetConnection();
        m_notificationFeed.ResetConnection();
        if (m_renderHwnd) {
            SetWindowPos(m_renderHwnd, HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }
        if (m_inputHwnd) {
            SetWindowPos(m_inputHwnd, HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }
        m_lastInputRectPx = {};
        m_desktopWidgets.EnsureAboveDesktop();
        RemoveTrayIcon();
        CreateTrayIcon();
        return 0;
    }
    if (msg == HotkeyManager::StageSwitchMessage()) {
        m_hotkeys.HandleStageSwitchMessage(wParam, lParam);
        return 0;
    }

    switch (msg) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_HOTKEY:
            if (m_hotkeys.HandleHotkeyMessage(wParam)) return 0;
            break;
        case WM_DPICHANGED:
        case WM_DISPLAYCHANGE:
            UpdateMonitorMetrics(m_monitor);
            RebuildVisuals();
            ApplyTaskbarMode();
            ApplySuiteModules();
            SyncRunningApps();
            CheckOcclusion();
            Wake();
            return 0;
        case WM_SETTINGCHANGE:
            ApplyTheme(Theme::Detect());
            return 0;
        case kRecycleMessage: {
            bool hasItems = false;
            if (m_recycleBin.HandleNotify(wParam, lParam, hasItems)) {
                RefreshTrashIcon(hasItems);
            }
            return 0;
        }
        case kWindowEventMessage:
            SetTimer(hwnd, kTimerWindowSync, 160, nullptr);
            return 0;
        case kToastInterceptedMessage:
            // 已拦截并隐藏右下角原生 Toast，立即安排拉取最新通知并交由灵动岛或右上角菜单栏弹出
            SetTimer(hwnd, kTimerToastFetch, 110, nullptr);
            return 0;
        case WM_TIMER:
            if (wParam == kTimerWindowSync) {
                KillTimer(hwnd, kTimerWindowSync);
                m_windowTracker.Refresh();
                SyncRunningApps();
                CheckOcclusion();
                if (m_config.desktopWidgetsEnabled && !m_fullscreenActive) {
                    m_desktopWidgets.EnsureAboveDesktop();
                }
            } else if (wParam == kTimerToastFetch) {
                KillTimer(hwnd, kTimerToastFetch);
                m_notificationFeed.RequestRefresh(true);
                SetTimer(hwnd, kTimerToastDispatch, 240, nullptr);
            } else if (wParam == kTimerToastDispatch) {
                KillTimer(hwnd, kTimerToastDispatch);
                DispatchPendingNotifications();
            } else if (wParam == kTimerOcclusion) {
                // 看门狗：拖拽/按压过程中如果 WM_LBUTTONUP 丢失（跨窗口丢捕获、安全桌面等），
                // 空闲时 Step() 不会再被调用，图标会永久停留在拖拽层形成“悬空图标”。
                // 这里以 260ms 周期兜底，发现鼠标已松开就立即回滚到原槽位。
                if ((m_dragPhase != DragPhase::None || m_pressedIndex >= 0) &&
                    (GetAsyncKeyState(VK_LBUTTON) & 0x8000) == 0) {
                    if (m_dragPhase == DragPhase::Active) {
                        CancelDrag();
                    } else {
                        m_dragPhase = DragPhase::None;
                        m_pressedIndex = -1;
                    }
                    Wake();
                }
                // 校正悬停状态：启动应用后新窗口可能在光标下方出现，导致 Dock
                // 收不到 WM_MOUSELEAVE 而一直显示。这里定期用真实光标位置兜底，
                // 保证智能隐藏在启动应用后依然生效。
                POINT cursor{};
                if (GetCursorPos(&cursor)) {
                    const bool insideInput =
                        cursor.x >= m_lastInputRectPx.left && cursor.x < m_lastInputRectPx.right &&
                        cursor.y >= m_lastInputRectPx.top && cursor.y < m_lastInputRectPx.bottom;
                    if (!insideInput && m_pointerInside) {
                        m_pointerInside = false;
                        m_revealPending = false;
                        m_revealHoldSec = 0.0f;
                        Wake();
                    } else if (insideInput && !m_pointerInside && m_occludedHide && !m_revealActive &&
                               !m_fullscreenActive) {
                        // 兜底：若边缘 WM_MOUSEMOVE 被防唤起护盾或其它置顶窗吞掉，仍按真实光标位置唤出 Dock
                        m_pointerDipX = static_cast<float>(cursor.x - m_windowLeftPx) / m_dpiScale;
                        m_pointerDipY = static_cast<float>(cursor.y - m_windowTopPx) / m_dpiScale;
                        m_pointerInside = true;
                        m_revealPending = true;
                        Wake();
                    }
                }
                if (m_hideProgress.value > 0.80f && !m_revealActive && !m_fullscreenActive) {
                    if (m_inputHwnd && IsWindow(m_inputHwnd) &&
                        (GetWindowLongPtrW(m_inputHwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0) {
                        SetWindowPos(m_inputHwnd, HWND_TOPMOST, 0, 0, 0, 0,
                                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                    }
                    if (m_renderHwnd && IsWindow(m_renderHwnd) &&
                        (GetWindowLongPtrW(m_renderHwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0) {
                        SetWindowPos(m_renderHwnd, HWND_TOPMOST, 0, 0, 0, 0,
                                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                    }
                }
                if (m_fullscreenActive || (m_bgPollTick % 2) == 0) {
                    CheckOcclusion();
                    if (m_config.desktopWidgetsEnabled && !m_fullscreenActive) {
                        m_desktopWidgets.EnsureAboveDesktop();
                    }
                }
                m_taskbar.EnforceHidden();
                PollBackgroundFeeds();
                CheckMultiMonitorFollow();
                m_stageManager.CheckAutoHide();
                m_hotkeys.PollHotCorners(m_monitor, 0.26f);
            }
            return 0;
        case kTrayMessage:
            if (LOWORD(lParam) == WM_RBUTTONUP || LOWORD(lParam) == WM_CONTEXTMENU) {
                POINT pt{};
                GetCursorPos(&pt);
                ShowGlobalContextMenu(pt.x, pt.y);
            } else if (LOWORD(lParam) == WM_LBUTTONDBLCLK) {
                m_settings.Show(m_config, m_theme, m_dpiScale);
            }
            return 0;
        case WM_ENDSESSION:
            if (wParam) {
                m_notificationFeed.ConfigureNativeToastSuppression(false, nullptr, 0);
                m_trafficLights.Shutdown();
                m_hotkeys.ConfigureStageSwitcher(false, L"alt+tab");
                m_stageManager.RestoreAllManagedWindows();
                m_menuBar.Shutdown();
                m_taskbar.RestoreAll();
            }
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd, kTimerWindowSync);
            KillTimer(hwnd, kTimerOcclusion);
            KillTimer(hwnd, kTimerToastFetch);
            KillTimer(hwnd, kTimerToastDispatch);
            m_notificationFeed.ConfigureNativeToastSuppression(false, nullptr, 0);
            m_trafficLights.Shutdown();
            m_hotkeys.ConfigureStageSwitcher(false, L"alt+tab");
            m_windowTracker.Stop();
            m_recycleBin.Unregister();
            m_stageManager.RestoreAllManagedWindows();
            m_menuBar.Shutdown();
            m_taskbar.RestoreAll();
            RemoveTrayIcon();
            PostQuitMessage(0);
            return 0;
        default:
            if (msg == TaskbarController::AppBarCallbackMessage()) {
                m_taskbar.HandleAppBarCallback(wParam, lParam);
                return 0;
            }
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT DockWindow::HandleInputMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_MOUSEMOVE: {
            if (!m_trackingLeave && m_dragPhase != DragPhase::Active && wParam != 0x7E57) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                m_trackingLeave = true;
            }
            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ClientToScreen(hwnd, &pt);
            m_pointerDipX = static_cast<float>(pt.x - m_windowLeftPx) / m_dpiScale;
            m_pointerDipY = static_cast<float>(pt.y - m_windowTopPx) / m_dpiScale;
            m_pointerInside = true;

            if (m_occludedHide && !m_revealActive && !m_fullscreenActive) {
                m_revealPending = true;
            }

            if (m_dragPhase == DragPhase::Pending && m_pressedIndex >= 0 &&
                static_cast<size_t>(m_pressedIndex) < m_items.size() &&
                IsDraggableSlot(m_items[m_pressedIndex]->kind)) {
                const float dx = m_pointerDipX - m_dragStartDipX;
                const float dy = m_pointerDipY - m_dragStartDipY;
                if (dx * dx + dy * dy >= 36.0f) {
                    BeginDragFrom(static_cast<size_t>(m_pressedIndex), m_pointerDipX, m_pointerDipY);
                }
            } else if (m_dragPhase == DragPhase::Active) {
                UpdateDrag(m_pointerDipX, m_pointerDipY);
            }

            Wake();
            return 0;
        }

        case WM_MOUSELEAVE:
            m_trackingLeave = false;
            m_revealPending = false;
            m_revealHoldSec = 0.0f;
            if (m_dragPhase != DragPhase::Active) {
                m_pointerInside = false;
                m_pressedIndex = -1;
            }
            Wake();
            return 0;

        case WM_LBUTTONDOWN: {
            m_contextMenu.Hide();
            m_preview.Hide();
            m_trayPopup.Hide();
            m_stackPopup.Hide();
            SetCapture(hwnd);
            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ClientToScreen(hwnd, &pt);
            const float dipX = static_cast<float>(pt.x - m_windowLeftPx) / m_dpiScale;
            const float dipY = static_cast<float>(pt.y - m_windowTopPx) / m_dpiScale;
            m_pressedIndex = DockLayout::HitTest(m_layout, dipX, dipY);
            if (m_pressedIndex >= 0) {
                m_dragPhase = DragPhase::Pending;
                m_dragStartDipX = dipX;
                m_dragStartDipY = dipY;
            }
            Wake();
            return 0;
        }

        case WM_LBUTTONUP: {
            const DragPhase phase = m_dragPhase;
            const int pressedIdx = m_pressedIndex;
            m_releasingCapture = true;
            if (GetCapture() == hwnd) ReleaseCapture();
            m_releasingCapture = false;

            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ClientToScreen(hwnd, &pt);
            const float dipX = static_cast<float>(pt.x - m_windowLeftPx) / m_dpiScale;
            const float dipY = static_cast<float>(pt.y - m_windowTopPx) / m_dpiScale;

            if (phase == DragPhase::Active) {
                FinishDrag(true);
                m_pointerDipX = dipX;
                m_pointerDipY = dipY;
                m_pointerInside = (dipX >= m_layout.interactiveLeft && dipX <= m_layout.interactiveRight &&
                                   dipY >= m_layout.interactiveTop && dipY <= m_layout.interactiveBottom);
                m_trackingLeave = false;
            } else {
                const int hit = DockLayout::HitTest(m_layout, dipX, dipY);
                if (pressedIdx >= 0 && pressedIdx == hit && static_cast<size_t>(hit) < m_items.size()) {
                    auto& item = *m_items[hit];
                    const bool shiftHeld = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

                    if (item.kind == DockSlotKind::Launchpad) {
                        ToggleLaunchpad();
                    } else if (item.kind == DockSlotKind::Music) {
                        // 点击 Dock 音乐胶囊直接唤起网易云音乐或用户指定的音乐软件（悬停可弹出播放控台）
                        OpenAssociatedMusicPlayer();
                        if (m_config.enableBounce) {
                            item.bouncesRemaining = 2;
                            item.bounceElapsed = 0.0f;
                        }
                    } else if (item.kind == DockSlotKind::Tray) {
                        ToggleTrayPopupAtSlot();
                    } else if (item.kind == DockSlotKind::Power) {
                        if (static_cast<size_t>(hit) < m_layout.items.size()) {
                            const auto& l = m_layout.items[hit];
                            const int ax =
                                m_windowLeftPx + static_cast<int>(std::lround(l.centerX * m_dpiScale));
                            const int ay = m_windowTopPx + static_cast<int>(std::lround(l.y * m_dpiScale));
                            ShowPowerMenu(ax, ay);
                        }
                    } else if (item.kind == DockSlotKind::Trash) {
                        Launcher::LaunchAsync(L"shell:RecycleBinFolder");
                    } else if (item.kind == DockSlotKind::Stack ||
                               (item.kind == DockSlotKind::Pinned && item.windows.empty() &&
                                IsExistingDirectoryPath(item.config.target))) {
                        if (shiftHeld) {
                            Launcher::LaunchAsync(item.config.target);
                        } else if (static_cast<size_t>(hit) < m_layout.items.size()) {
                            const auto& l = m_layout.items[hit];
                            const int ax =
                                m_windowLeftPx + static_cast<int>(std::lround(l.centerX * m_dpiScale));
                            const int ay = m_windowTopPx + static_cast<int>(std::lround(l.y * m_dpiScale));
                            m_stackPopup.Show(Str::ExpandEnv(item.config.target), item.config.name, ax, ay,
                                              m_theme, m_dpiScale);
                        }
                    } else if (item.kind == DockSlotKind::Minimized) {
                        Launcher::ActivateWindow(item.minimizedHwnd);
                        BeginHideAfterLaunch();
                    } else if (!item.windows.empty()) {
                        std::vector<HWND> hwnds;
                        for (const auto& w : item.windows) {
                            if (w.hwnd && IsWindow(w.hwnd)) hwnds.push_back(w.hwnd);
                        }
                        if (hwnds.size() == 1 && hwnds[0] == GetForegroundWindow() &&
                            !IsIconic(hwnds[0]) && m_config.enableMinimizeAnim) {
                            // 捕获真实画面并播放 macOS「咻」一下吸入该槽位的 Genie 神奇动画
                            const auto& l = m_layout.items[hit];
                            const int dstX =
                                m_windowLeftPx + static_cast<int>(std::lround(l.centerX * m_dpiScale));
                            const int dstY =
                                m_windowTopPx + static_cast<int>(std::lround(l.centerY * m_dpiScale));
                            if (!m_genie.MinimizeWindowWithGenie(hwnds[0], dstX, dstY, m_monitor)) {
                                Launcher::MinimizeWindow(hwnds[0]);
                            }
                        } else if (HWND minimized = Launcher::ActivateOrToggleApp(hwnds)) {
                            TriggerMinimizeTrailForSlot(static_cast<size_t>(hit), minimized);
                        } else if (!hwnds.empty()) {
                            // 应用窗口已被激活/切换，立即收起 Dock。
                            BeginHideAfterLaunch();
                        }
                    } else {
                        // 若该固定应用其实已在后台系统托盘运行（例如微信/QQ关闭到托盘），
                        // 优先通过 Explorer 原生托盘点击唤醒已登录原实例，避免重复启动 exe 拉起未登录新窗口；
                        // 否则委托 explorer.exe 启动（保留 .lnk 自身工作目录与参数）。
                        const std::wstring resolvedExe =
                            !item.identity.exePathLower.empty() ? item.identity.exePathLower
                                                                : item.identity.exeNameLower;
                        TrayBridge::ActivateRunningTrayOrLaunchAsync(resolvedExe, item.config.name,
                                                                     item.config.target, item.config.args);
                        BeginHideAfterLaunch();
                        if (m_config.enableBounce) {
                            item.bouncesRemaining = 4;
                            item.bounceElapsed = 0.0f;
                        }
                    }
                }
            }
            m_dragPhase = DragPhase::None;
            m_pressedIndex = -1;
            Wake();
            return 0;
        }

        case WM_CAPTURECHANGED:
            if (m_releasingCapture) return 0;
            if (m_dragPhase == DragPhase::Active) {
                CancelDrag();
                Wake();
            } else {
                m_dragPhase = DragPhase::None;
                m_pressedIndex = -1;
            }
            return 0;

        case WM_RBUTTONUP:
            if (m_dragPhase == DragPhase::None) {
                POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                ClientToScreen(hwnd, &pt);
                const float dipX = static_cast<float>(pt.x - m_windowLeftPx) / m_dpiScale;
                const float dipY = static_cast<float>(pt.y - m_windowTopPx) / m_dpiScale;
                const int hit = DockLayout::HitTest(m_layout, dipX, dipY);
                if (hit >= 0 && static_cast<size_t>(hit) < m_items.size() &&
                    static_cast<size_t>(hit) < m_layout.items.size()) {
                    const auto& l = m_layout.items[hit];
                    const int anchorX = m_windowLeftPx + static_cast<int>(std::lround(l.centerX * m_dpiScale));
                    const int anchorY = m_windowTopPx + static_cast<int>(std::lround(l.y * m_dpiScale));
                    ShowItemContextMenu(static_cast<size_t>(hit), anchorX, anchorY);
                } else {
                    ShowGlobalContextMenu(pt.x, pt.y);
                }
            }
            return 0;

        case WM_APP + 10: {
            if (lParam == 3) {
                m_settings.Show(m_config, m_theme, m_dpiScale, static_cast<int>(wParam));
                return 0;
            }
            if (lParam == 4) { ToggleControlCenter(); return 0; }
            if (lParam == 5) { ToggleNotificationCenter(); return 0; }
            if (lParam == 6) { ToggleMissionControl(); return 0; }
            if (lParam == 7) { ToggleLaunchpad(); return 0; }
            if (lParam == 8) { ToggleStageManager(); return 0; }
            if (lParam == 9) {
                const int idx = FindMusicIndex();
                if (idx >= 0 && static_cast<size_t>(idx) < m_layout.items.size()) {
                    const auto& l = m_layout.items[idx];
                    m_musicPopup.Show(m_windowLeftPx + static_cast<int>(std::lround(l.centerX * m_dpiScale)),
                                      m_windowTopPx + static_cast<int>(std::lround(l.y * m_dpiScale)), m_theme,
                                      m_dpiScale);
                }
                return 0;
            }
            if (lParam == 10) { ToggleTrayPopupAtSlot(); return 0; }
            if (lParam == 11) {
                m_windowTracker.Refresh();
                m_stageSwitcher.Step(m_windowTracker.Apps(), false, m_monitor, m_dpiScale, m_theme);
                return 0;
            }
            if (lParam == 12) {
                m_config.desktopWidgetsEnabled = true;
                for (auto& w : m_config.widgets) w.enabled = true;
                ApplySuiteModules();
                return static_cast<LRESULT>(m_desktopWidgets.ActiveWidgetCount());
            }
            if (lParam == 13) { return m_menuBar.HasRealUserAvatar() ? 1 : 0; }
            if (lParam == 14) { return static_cast<LRESULT>(m_launchpad.AppCount()); }
            if (lParam == 15) { return static_cast<LRESULT>(m_desktopWidgets.ActiveWidgetCount()); }
            if (lParam == 16) { ToggleControlPanel(ControlPanelMode::Wifi, -1); return 0; }
            if (lParam == 17) { ToggleControlPanel(ControlPanelMode::Bluetooth, -1); return 0; }
            if (lParam == 18) { ToggleControlPanel(ControlPanelMode::Display, -1); return 0; }
            if (lParam == 19) { ToggleControlPanel(ControlPanelMode::Sound, -1); return 0; }
            if (lParam == 20) { ToggleControlPanel(ControlPanelMode::Battery, -1); return 0; }
            if (lParam == 21) { ToggleSpotlight(); return m_spotlight.IsVisible() ? 1 : 0; }
            if (lParam == 22) {
                // 切换灵动岛形态: wParam=0 胶囊, wParam=1 刘海屏, wParam=2 模拟通知弹出
                if (wParam == 2) {
                    SystemNotificationItem item;
                    item.appName = L"MacDock 3.1";
                    item.title = L"灵动岛独占系统通知";
                    item.body = L"已接管系统通知，右上角不再重复弹窗！";
                    m_dynamicIsland.ShowNotification(item);
                    return m_dynamicIsland.TakesOverNotifications() ? 1 : 0;
                }
                m_config.dynamicIslandEnabled = true;
                m_config.islandStyle = (wParam == 1) ? L"notch" : L"capsule";
                ApplySuiteModules();
                return m_dynamicIsland.IsEnabled() ? 1 : 0;
            }
            if (lParam == 23) {
                m_menuBar.RefreshStatus();
                return static_cast<LRESULT>(m_menuBar.BackgroundAppCount());
            }
            if (lParam == 24) {
                // 测试偏好设置窗口非置顶 + 最小化
                if (wParam == 1) {
                    m_settings.Minimize();
                    return m_settings.IsWindowMinimized() ? 1 : 0;
                }
                const LONG_PTR ex = GetWindowLongPtrW(m_settings.Hwnd(), GWL_EXSTYLE);
                return ((ex & WS_EX_TOPMOST) == 0) ? 1 : 0;
            }
            if (lParam == 25) {
                // 返回最近一次 Genie 神奇漏斗平均单帧渲染微秒数（用于性能回归验证）
                return static_cast<LRESULT>(std::lround(m_genie.LastAvgFrameMs() * 1000.0f));
            }
            if (lParam == 26) {
                // 触发右上角液态玻璃通知横幅测试
                SystemNotificationItem testItem;
                testItem.appName = L"Antigravity";
                testItem.title = L"MacDock v3.2 右上角通知已生效";
                testItem.body = L"所有系统通知现已从右上角液态玻璃区域弹出，并屏蔽右下角原生弹窗。";
                m_notificationCenter.ShowBanner(testItem, m_monitor, m_dpiScale, m_theme);
                return 1;
            }
            if (lParam == 27) {
                // 测试从顶部菜单栏指定 X 锚点正下方弹出托盘抽屉
                const int ax = (wParam > 0) ? static_cast<int>(wParam) : (m_monitorRightPx - 280);
                const int ay = m_monitorTopPx + m_menuBar.HeightPx() + 4;
                ToggleTrayPopupAt(ax, ay, true);
                if (m_trayPopup.Hwnd()) {
                    RECT tr{};
                    GetWindowRect(m_trayPopup.Hwnd(), &tr);
                    return static_cast<LRESULT>(tr.top);
                }
                return -1;
            }

            const size_t idx = static_cast<size_t>(wParam);
            if (idx < m_items.size() && m_items[idx]->kind != DockSlotKind::Separator) {
                if (lParam == 2 && idx < m_layout.items.size()) {
                    const auto& l = m_layout.items[idx];
                    ShowItemContextMenu(idx,
                                        m_windowLeftPx + static_cast<int>(std::lround(l.centerX * m_dpiScale)),
                                        m_windowTopPx + static_cast<int>(std::lround(l.y * m_dpiScale)));
                } else {
                    m_items[idx]->running = true;
                    if (lParam == 1) {
                        m_items[idx]->bouncesRemaining = 3;
                        m_items[idx]->bounceElapsed = 0.0f;
                    }
                    Wake();
                }
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
