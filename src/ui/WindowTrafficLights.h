#pragma once

#include <functional>
#include <unordered_map>

class WindowTrafficLights {
public:
    using MinimizeCallback = std::function<void(HWND targetHwnd)>;

    WindowTrafficLights() = default;
    WindowTrafficLights(const WindowTrafficLights&) = delete;
    WindowTrafficLights& operator=(const WindowTrafficLights&) = delete;
    ~WindowTrafficLights();

    void Initialize(HINSTANCE hInst, MinimizeCallback onMinimize);
    void SetEnabled(bool enabled);
    void RefreshForeground();
    void Shutdown();

    bool IsEnabled() const { return m_enabled; }
    static void EmergencyRestoreAllStyles();

private:
    static LRESULT CALLBACK LeftWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK RightMaskWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static void CALLBACK WinEventProc(HWINEVENTHOOK hook, DWORD event, HWND hwnd, LONG idObject,
                                      LONG idChild, DWORD idEventThread, DWORD dwmsEventTime);

    LRESULT HandleLeftMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleRightMaskMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    bool IsEligibleAppWindow(HWND hwnd) const;
    void AttachToWindow(HWND target);
    void HideOverlays();
    void UpdateOverlayPositions(bool resampleColor);
    void RenderLeftLayered();
    void RenderRightMaskLayered();
    void RestoreAllModifiedStyles();

    static WindowTrafficLights* s_instance;

    HINSTANCE m_hInst = nullptr;
    MinimizeCallback m_onMinimize;
    HWND m_leftHwnd = nullptr;
    HWND m_rightMaskHwnd = nullptr;
    HWINEVENTHOOK m_hookFg = nullptr;
    HWINEVENTHOOK m_hookDestroy = nullptr;
    HWINEVENTHOOK m_hookLoc = nullptr;

    winrt::com_ptr<IWICImagingFactory> m_wicFactory;
    winrt::com_ptr<ID2D1Factory1> m_d2dFactory;

    bool m_enabled = false;
    HWND m_targetHwnd = nullptr;
    float m_dpiScale = 1.0f;
    bool m_hoverGroup = false;
    int m_hoverBtn = -1;  // 0=Close, 1=Min, 2=Max
    COLORREF m_sampledTitleBg = RGB(30, 32, 36);
    bool m_needsRightMask = false;

    bool m_leftRendered = false;
    float m_lastLeftDpi = 0.0f;
    COLORREF m_lastLeftColor = 0;
    bool m_lastLeftHoverGroup = false;
    int m_lastLeftHoverBtn = -2;

    bool m_rightRendered = false;
    float m_lastRightDpi = 0.0f;
    COLORREF m_lastRightColor = 0;

    std::unordered_map<HWND, LONG_PTR> m_savedStyles;
};
