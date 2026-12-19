#pragma once

#include <functional>
#include <string>
#include <vector>

#include "app/Theme.h"
#include "render/GlassSurfaceWindow.h"
#include "shell/SystemAudio.h"
#include "shell/TrayBridge.h"
#include "shell/UserProfile.h"
#include "ui/ControlCenterWindow.h"

class CompositionHost;
class ContextMenuWindow;
class GraphicsDevice;

// 1:1 仿 macOS / iOS 26 液态玻璃顶部菜单栏（28 DIP · v3.2 升级）：
// • 左侧：当前 Windows 登录账户真实头像与用户名菜单 + 当前活动应用名 + 「窗口」菜单 + 「前往」菜单
// • 右侧：真实后台常驻应用【原色高清图标】完整展示 + 一键收缩/展开按钮 (‹ / ›) + 右键固定常用后台到菜单栏 +
//         托盘抽屉（点击在正下方弹出！）+ Wi-Fi + 蓝牙 + 亮度 + 音量 + 内嵌电量百分比电池 + Spotlight 搜索 + 控制中心 + 时钟通知
class MenuBarWindow {
public:
    struct Callbacks {
        std::function<void()> onOpenPreferences;
        std::function<void(ControlPanelMode mode, int anchorScreenX)> onOpenControlPanel;
        std::function<void()> onToggleNotificationCenter;
        std::function<void()> onToggleSpotlight;
        std::function<void()> onToggleLaunchpad;
        std::function<void()> onToggleMissionControl;
        std::function<void()> onToggleStageManager;
        std::function<void()> onToggleWindowTrafficLights;
        std::function<void()> onToggleDesktopIcons;
        std::function<void()> onToggleNativeTaskbar;
        std::function<void(int anchorScreenX, int anchorScreenY)> onOpenTrayDrawer;
        std::function<void(bool collapsed)> onSetTrayCollapsed;
        std::function<void(const std::wstring& pinKey)> onTogglePinTrayApp;
        std::function<bool()> isNativeTaskbarHidden;
        std::function<bool()> isStageManagerEnabled;
        std::function<bool()> isWindowTrafficLightsEnabled;
        std::function<size_t()> getUnreadNotificationCount;
        std::function<HWND()> getForegroundWindow;
        std::function<void()> onQuit;
    };

    MenuBarWindow() = default;
    MenuBarWindow(const MenuBarWindow&) = delete;
    MenuBarWindow& operator=(const MenuBarWindow&) = delete;
    ~MenuBarWindow();

    void Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx,
                    ContextMenuWindow& contextMenu, Callbacks callbacks);
    void Configure(bool enabled, bool reserveTop, HMONITOR monitor, float dpiScale, const Theme& theme,
                   bool trayCollapsed = false, const std::vector<std::wstring>& pinnedTrayApps = {});
    void SyncTrayPreferences(bool trayCollapsed, const std::vector<std::wstring>& pinnedTrayApps);
    void ApplyTheme(const Theme& theme);
    void SetActiveAppName(const std::wstring& appName);
    void RefreshStatus();
    // 与 Dock 共享 FullscreenDetector：全屏游戏/视频时把菜单栏整体移出屏幕顶部，退出后滑回。
    void SetFullscreenHidden(bool hidden);
    void HandleTaskbarCreated();
    void Shutdown();

    bool IsEnabled() const { return m_enabled; }
    bool HasRealUserAvatar() const { return !m_userProfile.avatarBitmap.Empty(); }
    size_t BackgroundAppCount() const { return m_bgApps.size(); }
    const std::vector<BackgroundTrayApp>& BackgroundApps() const { return m_bgApps; }
    uint64_t BackgroundAppsRevision() const { return m_bgAppsRevision; }
    const std::wstring& UserDisplayName() const { return m_userProfile.displayName; }
    HWND Hwnd() const { return m_hwnd; }
    int HeightPx() const { return m_heightPx; }

private:
    enum class BarItemId {
        None,
        Logo,
        ActiveApp,
        WindowMenu,
        GoMenu,
        BgApp,
        BgCollapse,
        TrayQuick,
        Wifi,
        Bluetooth,
        Display,
        Volume,
        Battery,
        Search,
        ControlCenter,
        Clock,
    };

    struct BarHitItem {
        BarItemId id = BarItemId::None;
        int bgIndex = -1;
        float xDip = 0.0f;
        float wDip = 0.0f;
        std::wstring text;
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    bool IsTrayAppPinned(const std::wstring& pinKey) const;
    void RegisterTopAppBar();
    void UnregisterTopAppBar();
    void RebuildLayout();
    void Redraw();
    int HitTest(float dipX) const;
    void HandleItemClick(const BarHitItem& item, bool rightClick);
    void ShowLogoMenu(int screenX, int screenY);
    void ShowAppMenu(int screenX, int screenY);
    void ShowWindowMenu(int screenX, int screenY);
    void ShowGoMenu(int screenX, int screenY);

    HWND m_hwnd = nullptr;
    GraphicsDevice* m_gfx = nullptr;
    ContextMenuWindow* m_contextMenu = nullptr;
    GlassSurfaceWindow m_glass;
    Callbacks m_callbacks;
    UserAccountProfile m_userProfile;

    winrt::com_ptr<IDWriteTextFormat> m_boldFmt;
    winrt::com_ptr<IDWriteTextFormat> m_regFmt;
    winrt::com_ptr<IDWriteTextFormat> m_batInsideFmt;
    winrt::com_ptr<IDWriteTextFormat> m_smallBadgeFmt;

    bool m_enabled = false;
    bool m_reserveTop = false;
    bool m_fullscreenHidden = false;
    bool m_appBarRegistered = false;
    HMONITOR m_monitor = nullptr;
    float m_dpiScale = 1.0f;
    Theme m_theme{};
    int m_monLeftPx = 0;
    int m_monTopPx = 0;
    int m_widthPx = 1920;
    int m_heightPx = 28;
    float m_widthDip = 1920.0f;

    std::wstring m_activeAppName = L"桌面";
    std::wstring m_clockText;
    bool m_wifiConnected = true;
    float m_volumeLevel = 0.6f;
    bool m_volumeMuted = false;
    BatteryInfo m_battery{};
    size_t m_unreadNotifs = 0;
    int m_bgRefreshCounter = 0;
    bool m_trayCollapsed = false;
    size_t m_hiddenBgCount = 0;
    uint64_t m_bgAppsRevision = 0;
    std::vector<std::wstring> m_pinnedTrayApps;
    std::vector<BackgroundTrayApp> m_bgApps;

    std::vector<BarHitItem> m_items;
    int m_hoverIndex = -1;
};
