#pragma once

// 这里使用物理屏幕坐标（rcMonitor），不能用扣除任务栏/菜单栏后的 rcWork。
namespace FullscreenGeometry {

struct Style {
    bool maximized;
    bool popup;
    bool framed;

    bool BorderlessPopup() const { return popup && !framed; }
};

template <typename Rect>
bool CoversMonitor(const Rect& bounds, const Rect& monitor, Style style) {
    // 普通最大化窗口在任务栏隐藏时也能铺满屏幕。仅为无框 WS_POPUP 放行最大化标志。
    if (style.maximized && !style.BorderlessPopup()) return false;

    // 部分无边框游戏在缩放或 DWM 取整后与显示器边界相差一两个物理像素。
    const int tolerance = style.BorderlessPopup() ? 2 : 0;
    return bounds.left <= monitor.left + tolerance && bounds.top <= monitor.top + tolerance &&
           bounds.right >= monitor.right - tolerance && bounds.bottom >= monitor.bottom - tolerance;
}

}  // namespace FullscreenGeometry
