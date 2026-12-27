#pragma once

struct OcclusionState {
    bool fullscreen = false;  // 存在独占全屏游戏或无边框全屏应用覆盖当前显示器
    bool occluded = false;    // 存在可见未最小化的普通窗口与 Dock 区域相交
};

namespace FullscreenDetector {
// 仅判断窗口样式和覆盖范围，调用方负责过滤不可见、非前台及系统窗口。
bool CoversMonitor(HWND hwnd, const RECT& frame, const RECT& monitor);
OcclusionState Detect(HMONITOR monitor, const RECT& dockScreenRectPx);
}  // namespace FullscreenDetector
