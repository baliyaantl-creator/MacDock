#pragma once

#include <functional>
#include <string>

#include "app/Theme.h"
#include "core/Spring.h"
#include "shell/MediaSession.h"
#include "shell/NotificationFeed.h"

class CompositionHost;
class GraphicsDevice;

// MacDock v3.1 满血双形态灵动岛（Dynamic Island）：
// • 支持「灵动胶囊 (capsule)」与「MacBook 刘海屏 (notch，贴顶凹耳真贝塞尔曲线)」两种视觉形态
// • 支持系统通知独占弹出开关：开启后新系统通知从灵动岛弹性展开，右上角不再重复横幅弹窗
// • 120-240Hz 弹簧物理动画、实时声波频谱、同步歌词展示、悬停展开音乐控台与点击直达关联播放器
class DynamicIslandWindow {
public:
    struct Callbacks {
        std::function<void()> onOpenMusicPlayer;
        std::function<void()> onOpenNotificationCenter;
    };

    DynamicIslandWindow() = default;
    DynamicIslandWindow(const DynamicIslandWindow&) = delete;
    DynamicIslandWindow& operator=(const DynamicIslandWindow&) = delete;
    ~DynamicIslandWindow();

    void Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx, MediaSession& media,
                    Callbacks callbacks);
    void Configure(bool enabled, const std::wstring& style, bool takeOverNotifications, HMONITOR monitor,
                   float dpiScale, const Theme& theme, bool menuBarEnabled);
    void ApplyTheme(const Theme& theme);

    // 由灵动岛接管并弹出新系统通知（自动展开 4.6 秒后顺滑收回）。
    void ShowNotification(const SystemNotificationItem& item);

    void RefreshMedia();
    bool IsEnabled() const { return m_enabled; }
    bool TakesOverNotifications() const { return m_enabled && m_takeOverNotifications; }
    HWND Hwnd() const { return m_hwnd; }

private:
    enum class HitZone { None, Body, Prev, PlayPause, Next, CloseNotif };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void ComputeTargetGeometry(float& outWDip, float& outHDip, float& outTopDip, float& outRadiusDip) const;
    void EnsureAnimTimer(UINT intervalMs);
    void StopAnimTimer();
    void StepPhysics(float dt);
    void Redraw();
    HitZone HitTest(float localDipX, float localDipY) const;

    HWND m_hwnd = nullptr;
    CompositionHost* m_host = nullptr;
    GraphicsDevice* m_gfx = nullptr;
    MediaSession* m_media = nullptr;
    Callbacks m_callbacks;

    wuc::Desktop::DesktopWindowTarget m_target{nullptr};
    wuc::ContainerVisual m_root{nullptr};
    wuc::SpriteVisual m_canvas{nullptr};
    wuc::CompositionDrawingSurface m_surface{nullptr};

    winrt::com_ptr<IDWriteTextFormat> m_titleFmt;
    winrt::com_ptr<IDWriteTextFormat> m_subFmt;
    winrt::com_ptr<IDWriteTextFormat> m_lyricFmt;
    winrt::com_ptr<IDWriteTextFormat> m_smallFmt;

    bool m_enabled = false;
    bool m_notchMode = false;
    bool m_takeOverNotifications = true;
    bool m_menuBarEnabled = true;
    HMONITOR m_monitor = nullptr;
    float m_dpiScale = 1.0f;
    Theme m_theme{};

    int m_monLeftPx = 0;
    int m_monTopPx = 0;
    int m_monWidthPx = 1920;
    int m_canvasWidthPx = 440;
    int m_canvasHeightPx = 190;
    float m_canvasWidthDip = 440.0f;
    float m_canvasHeightDip = 190.0f;

    Spring m_curW{176.0f, 0.0f, 176.0f};
    Spring m_curH{30.0f, 0.0f, 30.0f};
    Spring m_curTop{4.0f, 0.0f, 4.0f};
    Spring m_curRadius{15.0f, 0.0f, 15.0f};

    bool m_pointerInside = false;
    HitZone m_hoverZone = HitZone::None;
    float m_wavePhase = 0.0f;

    bool m_showingNotif = false;
    float m_notifRemainSec = 0.0f;
    SystemNotificationItem m_notifItem{};
    MediaSnapshot m_snap{};

    UINT m_animTimerMs = 0;
    ULONGLONG m_lastStepMs = 0;
    int m_lastWinX = 0;
    int m_lastWinY = 0;
    int m_lastWinW = 0;
    int m_lastWinH = 0;
    bool m_winShown = false;
};
