#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "app/Config.h"
#include "app/Theme.h"
#include "core/Spring.h"
#include "dock/DockEffects.h"
#include "dock/DockLayout.h"
#include "dock/DockMusicPopupWindow.h"
#include "dock/DockPreviewWindow.h"
#include "dock/DockTooltip.h"
#include "dock/DockTrayPopupWindow.h"
#include "dock/StackPopupWindow.h"
#include "island/DynamicIslandWindow.h"
#include "render/CompositionHost.h"
#include "render/GlassPlate.h"
#include "render/GraphicsDevice.h"
#include "shell/AppResolver.h"
#include "shell/DropTarget.h"
#include "shell/FullscreenDetector.h"
#include "shell/HotkeyManager.h"
#include "shell/IconExtractor.h"
#include "shell/MediaSession.h"
#include "shell/NotificationFeed.h"
#include "shell/RecycleBin.h"
#include "shell/TaskbarController.h"
#include "shell/WeatherService.h"
#include "shell/WindowTracker.h"
#include "stage/StageManager.h"
#include "stage/StageSwitcherOverlay.h"
#include "ui/ContextMenuWindow.h"
#include "ui/ControlCenterWindow.h"
#include "ui/DesktopWidgetsWindow.h"
#include "ui/GenieMinimizeOverlay.h"
#include "ui/LaunchpadWindow.h"
#include "ui/MenuBarWindow.h"
#include "ui/MissionControlWindow.h"
#include "ui/NotificationCenterWindow.h"
#include "ui/SettingsWindow.h"
#include "ui/SpotlightWindow.h"
#include "ui/WindowTrafficLights.h"

class DockWindow {
public:
    using WakeCallback = std::function<void()>;

    DockWindow() = default;
    DockWindow(const DockWindow&) = delete;
    DockWindow& operator=(const DockWindow&) = delete;
    ~DockWindow();

    void Create(HINSTANCE hInst, const DockConfig& config, WakeCallback onWake);
    void ReloadConfig(const DockConfig& config);
    void HandleDeviceLost();

    // 推进一帧动画并应用到 Composition 视觉树，返回是否仍有动画在运行。
    bool Step(float dt);

    HWND RenderHwnd() const { return m_renderHwnd; }
    HWND InputHwnd() const { return m_inputHwnd; }

private:
    struct ItemEntry {
        DockSlotKind kind = DockSlotKind::Pinned;
        DockItemConfig config;
        ResolvedAppIdentity identity;
        std::wstring recentKey;
        HWND minimizedHwnd = nullptr;
        std::vector<TrackedWindow> windows;
        std::vector<DWORD> pids;

        IconBitmap bitmap;
        wuc::SpriteVisual visual{nullptr};
        wuc::CompositionSurfaceBrush brush{nullptr};
        wuc::CompositionDrawingSurface surface{nullptr};
        wuc::CompositionColorBrush separatorBrush{nullptr};
        wuc::SpriteVisual indicatorVisual{nullptr};

        Spring scale{1.0f, 0.0f, 1.0f};
        Spring pressDim{1.0f, 0.0f, 1.0f};
        Spring appearance{1.0f, 0.0f, 1.0f};
        Spring shiftX{0.0f, 0.0f, 0.0f};
        Spring indicatorOpacity{0.0f, 0.0f, 0.0f};

        bool running = false;
        bool trayResident = false;  // 无窗口但驻留在系统托盘（只在右上角菜单栏展示）
        DWORD trayPid = 0;          // 托盘驻留进程 PID（用于判断是否已彻底退出）
        int bouncesRemaining = 0;
        float bounceElapsed = -1.0f;
        float prevLayoutX = 0.0f;
        bool hasPrevLayoutX = false;
    };

    enum class DragPhase { None, Pending, Active };

    static LRESULT CALLBACK RenderWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK InputWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    LRESULT HandleRenderMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleInputMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void UpdateMonitorMetrics(HMONITOR preferredMonitor = nullptr);
    void ApplyTaskbarMode();
    void ApplySuiteModules();
    void ApplyLiveConfig(const DockConfig& updated, bool persist);
    void RebuildPlate();
    void RebuildVisuals();
    IconBitmap ExtractItemIcon(const DockItemConfig& cfg, int extractPx);
    std::unique_ptr<ItemEntry> CreateIconEntry(DockSlotKind kind, const DockItemConfig& cfg, IconBitmap bmp);
    std::unique_ptr<ItemEntry> CreateSeparatorEntry();
    void EnsureSeparator();
    void UploadItemSurface(ItemEntry& item);
    void RenderBuiltinIconSurface(ItemEntry& item);
    void RenderMusicSlotSurface(ItemEntry& item, const MediaSnapshot& snap);
    void RefreshMusicSlotIfChanged();
    void RefreshTrashIcon(bool hasItems);
    void SyncRunningApps();
    bool NeedsTrayResidentResync() const;
    void CheckOcclusion();
    void CheckMultiMonitorFollow();
    void PollBackgroundFeeds();
    void DispatchPendingNotifications();
    void ApplyLayout(const DockLayoutResult& layout);
    void SyncInputWindowBounds(const DockLayoutResult& layout);
    // 启动/激活应用后立即收起 Dock，并保持隐藏直到用户再次触边唤出。
    void BeginHideAfterLaunch();
    void ApplyTheme(const Theme& theme);
    void Wake();

    // 悬停预览 & 音乐悬停控台 & 神奇最小化吸入动画
    void UpdateWindowPreviewHover(int hoverIdx, float dt);
    void UpdateMusicPopupHover(int hoverIdx, float dt);
    void GetDockTargetScreenPointForHwnd(HWND hwnd, int& outScreenX, int& outScreenY) const;
    void MinimizeHwndToDockWithGenie(HWND hwnd);
    void TriggerMinimizeTrailForHwnd(HWND hwnd);
    void TriggerMinimizeTrailForSlot(size_t slotIndex, HWND hwnd);

    // 内部拖拽重排 & 拖出移除（同时支持左侧固定应用与右侧功能模块！）
    void BeginDragFrom(size_t index, float dipX, float dipY);
    void UpdateDrag(float dipX, float dipY);
    void FinishDrag(bool commit);
    void CancelDrag();
    void SyncPinnedToConfig();
    void SyncRightModulesToConfig();
    void MoveRightModule(DockSlotKind kind, int delta);
    void SetRightModuleVisible(DockSlotKind kind, bool visible);
    void ChooseDownloadsStackFolder();
    void ChooseModuleCustomIcon(const std::wstring& moduleId);
    void ClearModuleCustomIcon(const std::wstring& moduleId);
    size_t FirstPinnedIndex() const;
    size_t PinnedCount() const;
    int FindRightAnchorIndex() const;
    int FindTrashIndex() const;
    int FindMusicIndex() const;
    int FindTrayIndex() const;
    // 开启 pinnedAppsMoveToRight 时，运行中的固定应用在左侧隐藏（改由右侧展示）。
    bool IsHiddenForRunning(const ItemEntry& item) const;

    // 外部 OLE 拖放（左侧固定区拖入固定 / 回收站拖入删除 / 右侧运行中应用悬停自动切窗）
    void RegisterExternalDropTarget();
    void RevokeExternalDropTarget();
    DWORD HandleExternalDragOver(POINT screenPt, const std::vector<std::wstring>& paths);
    void HandleExternalDragLeave();
    void HandleExternalDrop(POINT screenPt, const std::vector<std::wstring>& paths);
    bool CanExternalDragSwitchItem(size_t index, bool hasFilePaths) const;
    bool IsPointerInPinnedDropZone(float dipX, float dipY) const;
    std::wstring DragSwitchKeyForItem(size_t index) const;
    void StepExternalDragHoverSwitch();
    void ActivateDockItemForDrag(size_t index);

    // 右键毛玻璃菜单、添加项目、音乐软件关联、启动台固定切换与自定义图标
    void ShowItemContextMenu(size_t index, int anchorScreenX, int anchorScreenY);
    void ShowGlobalContextMenu(int anchorScreenX, int anchorScreenY);
    void ShowPowerMenu(int anchorScreenX, int anchorScreenY);
    void PinRecentItem(size_t index);
    void UnpinItem(size_t index, bool withPuff);
    bool IsTargetPinned(const std::wstring& target) const;
    bool TogglePinFromLaunchpad(const DockItemConfig& cfg);
    void ChooseAndAddDockItem();
    void OpenAssociatedMusicPlayer();
    void ChoosePreferredMusicApp();
    void ResetPreferredMusicApp();
    void ChooseCustomIcon(const std::wstring& pinnedTarget);
    void ClearCustomIcon(const std::wstring& pinnedTarget);

    // 配套 macOS 套件模块切换
    void ToggleControlCenter();
    void ToggleControlPanel(ControlPanelMode mode, int anchorScreenX = -1);
    void ToggleNotificationCenter();
    void ToggleLaunchpad();
    void ToggleSpotlight();
    void ToggleMissionControl();
    void ToggleStageManager();
    void ToggleWindowTrafficLights();
    void ToggleDynamicIsland();
    void ToggleDesktopIcons();
    void ToggleTrayPopupAtSlot();
    void ToggleTrayPopupAt(int anchorScreenX, int anchorScreenY, bool dropFromTop);
    bool IsTrayAppPinned(const std::wstring& pinKey) const;
    void TogglePinTrayApp(const std::wstring& pinKey);
    void SetTrayCollapsed(bool collapsed);
    void ToggleNativeTaskbarTemporary();
    void RestoreSystemTaskbarPermanent();
    void HandleHotkeyAction(HotkeyAction action);

    void CreateTrayIcon();
    void RemoveTrayIcon();

    HINSTANCE m_hInst = nullptr;
    DockConfig m_config;
    Theme m_theme;
    WakeCallback m_onWake;

    HWND m_renderHwnd = nullptr;
    HWND m_inputHwnd = nullptr;
    HMONITOR m_monitor = nullptr;
    NOTIFYICONDATAW m_trayIcon{};
    bool m_trayAdded = false;

    GraphicsDevice m_gfx;
    CompositionHost m_comp;
    GlassPlate m_plate;
    DockEffects m_effects;
    DockTooltip m_tooltip;
    DockPreviewWindow m_preview;
    DockMusicPopupWindow m_musicPopup;
    DockTrayPopupWindow m_trayPopup;
    StackPopupWindow m_stackPopup;
    RecycleBin m_recycleBin;
    WindowTracker m_windowTracker;
    TaskbarController m_taskbar;
    MediaSession m_mediaSession;
    NotificationFeed m_notificationFeed;
    WeatherService m_weatherService;
    ContextMenuWindow m_contextMenu;
    SettingsWindow m_settings;
    StageManager m_stageManager;
    StageSwitcherOverlay m_stageSwitcher;
    MenuBarWindow m_menuBar;
    DynamicIslandWindow m_dynamicIsland;
    SpotlightWindow m_spotlight;
    GenieMinimizeOverlay m_genie;
    WindowTrafficLights m_trafficLights;
    ControlCenterWindow m_controlCenter;
    MissionControlWindow m_missionControl;
    LaunchpadWindow m_launchpad;
    NotificationCenterWindow m_notificationCenter;
    DesktopWidgetsWindow m_desktopWidgets;
    HotkeyManager m_hotkeys;
    DockDropTarget* m_dropTarget = nullptr;

    winrt::com_ptr<IDWriteTextFormat> m_musicTitleFmt;
    winrt::com_ptr<IDWriteTextFormat> m_musicLyricFmt;
    std::wstring m_lastMusicSig;
    uint32_t m_lastMusicArtRev = 0;
    uint64_t m_lastSyncedBgAppsRev = 0;
    int m_bgPollTick = 0;

    wuc::ContainerVisual m_dockStage{nullptr};
    wuc::ContainerVisual m_itemsLayer{nullptr};
    wuc::ContainerVisual m_dragLayer{nullptr};
    std::vector<std::unique_ptr<ItemEntry>> m_items;

    float m_dpiScale = 1.0f;
    int m_monitorLeftPx = 0;
    int m_monitorTopPx = 0;
    int m_monitorRightPx = 1920;
    int m_monitorBottomPx = 1080;
    int m_windowLeftPx = 0;
    int m_windowTopPx = 860;
    int m_windowWidthPx = 1920;
    int m_windowHeightPx = 220;
    float m_containerDipW = 1920.0f;
    float m_containerDipH = 220.0f;

    bool m_pointerInside = false;
    bool m_trackingLeave = false;
    bool m_releasingCapture = false;
    float m_pointerDipX = 0.0f;
    float m_pointerDipY = 0.0f;
    int m_pressedIndex = -1;
    RECT m_lastInputRectPx{};
    DockLayoutResult m_layout{};

    // 悬停实时预览状态
    int m_previewCandidateIdx = -1;
    int m_previewShownIdx = -1;
    float m_previewHoverSec = 0.0f;
    float m_previewGraceSec = 0.0f;

    // 悬停音乐控制弹窗状态
    float m_musicHoverSec = 0.0f;
    float m_musicGraceSec = 0.0f;

    // 内部拖拽重排 / 拖出移除状态
    DragPhase m_dragPhase = DragPhase::None;
    std::unique_ptr<ItemEntry> m_draggedItem;
    float m_dragStartDipX = 0.0f;
    float m_dragStartDipY = 0.0f;
    float m_dragGrabOffsetX = 0.0f;
    float m_dragGrabOffsetY = 0.0f;
    float m_dragCurCenterDipX = 0.0f;
    float m_dragCurCenterDipY = 0.0f;
    float m_dragDrawSizeDip = 48.0f;
    float m_dragDrawWidthDip = 48.0f;
    float m_dragDrawHeightDip = 48.0f;
    int m_dragOriginalSlot = -1;
    int m_insertGapSlot = -1;
    bool m_dragDetached = false;
    bool m_draggingRightModule = false;
    bool m_layoutStructureChanged = false;
    int m_lastRaisedHoverIdx = -1;
    Spring m_insertGapWidth{0.0f, 0.0f, 0.0f};
    Spring m_dragOpacity{1.0f, 0.0f, 1.0f};

    // 外部 OLE 拖放状态
    bool m_extDropActive = false;
    bool m_extDropOverTrash = false;
    bool m_extDropOverSwitchTarget = false;
    bool m_extDropHasFilePaths = false;
    int m_extDragSwitchIdx = -1;
    float m_extDragSwitchProgress = 0.0f;
    StageDragHoverLogic m_extDragHover;

    // 智能隐藏 / 全屏避让状态
    bool m_occludedHide = false;
    bool m_fullscreenActive = false;
    bool m_revealActive = false;
    bool m_revealPending = false;
    // 从 Dock 启动/唤醒应用后强制收起，直到用户再次触边唤出 Dock。
    bool m_postLaunchHide = false;
    float m_revealHoldSec = 0.0f;
    float m_hideCooldownSec = 0.0f;
    Spring m_hideProgress{0.0f, 0.0f, 0.0f};
};
