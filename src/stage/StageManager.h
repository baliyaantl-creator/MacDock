#pragma once

#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "app/Theme.h"
#include "shell/IconExtractor.h"
#include "shell/WindowTracker.h"
#include "stage/StageLogic.h"

class CompositionHost;
class GraphicsDevice;

// 1:1 还原 macOS 原生台前调度（Stage Manager）：
// • 无外层呆板底框！每组窗口直接悬浮在桌面左侧壁纸之上
// • 真实 3D 透视侧倾窗口缩略卡片（左侧略高、右侧内收梯形透视 + 多窗错位层叠 + 柔和立体投影）
// • 每张侧倾窗口左下角叠放高清圆角超椭圆应用图标徽章（与 macOS 原生视觉完全一致）
// • 点击切换舞台，Shift+点击合并多应用做联合分屏舞台，舞台内窗口自动避让左侧预览区
class StageManager {
public:
    StageManager() = default;
    StageManager(const StageManager&) = delete;
    StageManager& operator=(const StageManager&) = delete;
    ~StageManager();

    void Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx);
    void Configure(bool enabled, bool autoHide, int maxGroups, HMONITOR monitor, float dpiScale,
                   const Theme& theme, bool menuBarVisible, bool useMacIcons = true);
    void ApplyTheme(const Theme& theme);
    void UpdateApps(const std::vector<TrackedApp>& apps);
    void ActivateAppGroup(const std::wstring& appKey, bool addToStage = false);
    // 供外部（例如 Dock 栏拖放悬停切窗）在拖放期间安全切换目标舞台，暂不最小化源窗口以免中断 DoDragDrop。
    void ActivateAppGroupForDrag(const std::wstring& appKey, bool addToStage = false);
    void CheckAutoHide();
    void RestoreAllManagedWindows();

    bool IsEnabled() const { return m_enabled; }
    bool WasRecentlyMinimizedByStage(HWND hwnd) const;
    static void EmergencyRestoreWindows();

private:
    struct GroupCard {
        std::wstring appKey;
        std::wstring appName;
        std::wstring exePath;
        std::wstring aumid;
        std::vector<HWND> hwnds;
        IconBitmap windowSnap;
        IconBitmap backWindowSnap;
        IconBitmap appIcon;
        float xDip = 0.0f;
        float yDip = 0.0f;
        float wDip = 148.0f;
        float hDip = 112.0f;
    };

    static LRESULT CALLBACK StripWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK TriggerWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    LRESULT HandleStripMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleTriggerMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void CaptureLiveStageSnapshots();
    void NudgeActiveStageWindowsAwayFromStrip();
    void RebuildCards(bool force = false);
    void ApplyStageVisibility();
    void Redraw();
    void UpdateStripPlacement();
    int HitTestCard(float lx, float ly) const;

    void RegisterDragDropTargets();
    void RevokeDragDropTargets();
    void HandleTriggerDragOver(POINT screenPt);
    void HandleStripDragOver(POINT screenPt);
    void HandleStripDragLeave();
    void StepDragHoverAt(int hit, POINT screenPt);
    void ActivateAppGroupForDragInternal(const std::wstring& appKey, bool addToStage, POINT screenPt,
                                         bool fromStrip);
    void OnDragHoverTimer();
    void OnDragFinishTimer();
    void EnsureDragHoverTimer(bool active);
    void EnsureDragFinishTimer(bool active);
    void ResetDragState(bool clearDeferredMinimize);

    HWND m_stripHwnd = nullptr;
    HWND m_triggerHwnd = nullptr;
    IDropTarget* m_stripDropTarget = nullptr;
    IDropTarget* m_triggerDropTarget = nullptr;
    CompositionHost* m_host = nullptr;
    GraphicsDevice* m_gfx = nullptr;

    wuc::Desktop::DesktopWindowTarget m_target{nullptr};
    wuc::ContainerVisual m_root{nullptr};
    wuc::SpriteVisual m_canvas{nullptr};
    wuc::CompositionDrawingSurface m_surface{nullptr};
    winrt::com_ptr<IDWriteTextFormat> m_badgeFmt;
    winrt::com_ptr<IDWriteTextFormat> m_tipFmt;
    float m_fmtDpiScale = 0.0f;

    bool m_enabled = false;
    bool m_autoHide = true;
    bool m_useMacIcons = true;
    int m_maxGroups = 4;
    bool m_menuBarVisible = true;
    HMONITOR m_monitor = nullptr;
    float m_dpiScale = 1.0f;
    Theme m_theme{};
    int m_winW = 190;
    int m_winH = 560;

    bool m_stripHiddenByAutoHide = false;
    bool m_pointerOverStrip = false;
    int m_hoverIndex = -1;

    // 外部拖放悬停自动切换状态（类似 Windows 任务栏/macOS 台前调度拖文件切窗）
    bool m_dragOverStrip = false;
    bool m_dragHoverTimerActive = false;
    bool m_dragFinishTimerActive = false;
    bool m_dragDeferMinimize = false;
    float m_dragHoverProgress = 0.0f;
    ULONGLONG m_dragReleaseTimeMs = 0;
    StageDragHoverLogic m_dragHover;

    StageSelectionLogic m_logic;
    std::vector<TrackedApp> m_apps;
    std::vector<GroupCard> m_cards;
    std::unordered_map<HWND, IconBitmap> m_liveWindowSnapshots;
    std::unordered_map<std::wstring, IconBitmap> m_iconCache;
    std::unordered_set<HWND> m_minimizedByUs;
    std::unordered_map<HWND, ULONGLONG> m_recentlyMinimizedByStageMs;
    ULONGLONG m_lastCaptureMs = 0;
    uint64_t m_snapshotRevision = 0;
    std::wstring m_lastCardsSig;
    ULONGLONG m_activationGraceUntilMs = 0;
    std::wstring m_pendingActiveKey;
};
