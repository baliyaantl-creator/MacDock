#pragma once

#include <functional>
#include <string>
#include <vector>

#include "app/Theme.h"
#include "core/Spring.h"
#include "render/GlassSurfaceWindow.h"
#include "shell/TrayBridge.h"

class CompositionHost;
class GraphicsDevice;

// iOS 26 / macOS 液态玻璃后台应用与系统托盘抽屉（v3.2）：
// • 完整枚举全部后台运行中应用（支持鼠标滚轮流畅滚动，绝不截断！）
// • 恢复所有后台应用原始彩色高清图标
// • 每个后台应用右侧自带固定星标/图钉按钮，一键固定到顶部菜单栏（收缩时常驻），同步顶栏收缩状态
// • 精确锚定在触发按钮正下方（顶部菜单栏点击）或正上方（底部 Dock 点击）
class DockTrayPopupWindow {
public:
    struct Callbacks {
        std::function<void()> onOpenWifiPanel;
        std::function<void()> onOpenBluetoothPanel;
        std::function<void()> onOpenControlCenter;
        std::function<void()> onOpenNotificationCenter;
        std::function<void()> onToggleNativeTaskbar;
        std::function<bool()> isNativeTaskbarHidden;
        std::function<bool(const std::wstring& pinKey)> isTrayAppPinned;
        std::function<void(const std::wstring& pinKey)> onTogglePinTrayApp;
        std::function<bool()> isTrayCollapsed;
        std::function<void()> onToggleTrayCollapsed;
    };

    DockTrayPopupWindow() = default;
    DockTrayPopupWindow(const DockTrayPopupWindow&) = delete;
    DockTrayPopupWindow& operator=(const DockTrayPopupWindow&) = delete;
    ~DockTrayPopupWindow();

    void Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx, Callbacks callbacks);
    void Toggle(int anchorScreenX, int anchorScreenY, bool dropFromTop, const Theme& theme, float dpiScale);
    void Hide();
    bool IsVisible() const { return m_visible; }
    HWND Hwnd() const { return m_hwnd; }

private:
    struct RectF {
        float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
        bool Contains(float px, float py) const {
            return px >= x && px <= x + w && py >= y && py <= y + h;
        }
    };

    struct QuickTile {
        int id = 0;
        std::wstring label;
        RectF rc{};
    };

    struct VisibleTrayHit {
        size_t appIndex = 0;
        RectF cardRc{};
        RectF pinRc{};
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void RefreshIcons();
    void RebuildVisibleTrayRects();
    float MaxListScrollDip() const;
    void StepPopAnim();
    void Redraw();

    HWND m_hwnd = nullptr;
    GlassSurfaceWindow m_glass;
    Callbacks m_callbacks;

    winrt::com_ptr<IDWriteTextFormat> m_titleFmt;
    winrt::com_ptr<IDWriteTextFormat> m_itemFmt;
    winrt::com_ptr<IDWriteTextFormat> m_centerFmt;
    winrt::com_ptr<IDWriteTextFormat> m_smallFmt;

    Theme m_theme{};
    float m_dpiScale = 1.0f;
    bool m_visible = false;
    int m_targetLeftPx = 0;
    int m_targetTopPx = 0;
    bool m_popFromTop = false;
    Spring m_animProgress{0.0f, 0.0f, 1.0f};

    float m_scrollDip = 0.0f;
    int m_hoverTray = -1;
    bool m_hoverPin = false;
    int m_hoverTile = -1;
    bool m_hoverFooter = false;
    bool m_hoverRefresh = false;
    bool m_hoverCollapse = false;

    // 右键弹出原生托盘菜单期间，避免因目标应用抢走激活而自动关闭抽屉；
    // 用户左键点击抽屉外部（包括原生菜单项）后才关闭。
    bool m_suppressDeactivateHide = false;
    bool m_leftButtonWasDown = false;

    std::vector<BackgroundTrayApp> m_bgApps;
    std::vector<VisibleTrayHit> m_trayHits;
    std::vector<QuickTile> m_tiles;
    RectF m_rcCollapse{};
    RectF m_rcRefresh{};
    RectF m_rcFooter{};
    RectF m_rcListViewport{};
};
