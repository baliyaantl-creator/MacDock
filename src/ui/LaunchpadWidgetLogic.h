#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

// 桌面启动台小组件的纯几何布局、抽屉折叠动画曲线与透明度计算逻辑（无 Win32 依赖，供 LayoutTests 单测）。
namespace LaunchpadWidgetLogic {

constexpr float kWidthDip = 368.0f;
constexpr float kExpandedHeightDip = 384.0f;
constexpr float kCollapsedHeightDip = 46.0f;
constexpr float kHeaderHeightDip = 46.0f;
constexpr float kPadDip = 14.0f;
constexpr float kExpandedRadiusDip = 24.0f;
constexpr float kCollapsedRadiusDip = 22.0f;
constexpr uint64_t kAnimDurationMs = 220;

inline bool OpacityChanged(float previous, float next, float epsilon = 0.001f) {
    return std::fabs(next - previous) > epsilon;
}

struct RectF {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    bool Empty() const { return w <= 0.0f || h <= 0.0f; }
    bool Contains(float px, float py) const {
        return !Empty() && px >= x && px <= x + w && py >= y && py <= y + h;
    }
};

struct HeaderLayout {
    RectF titleRect{};
    RectF countRect{};
    RectF prevRect{};
    RectF nextRect{};
    RectF toggleRect{};
    float expandHitMinX = kWidthDip;  // 折叠态下点击右侧区域（x >= expandHitMinX）即可展开
};

inline float EaseOutCubic(float t) {
    const float c = std::clamp(t, 0.0f, 1.0f);
    const float inv = 1.0f - c;
    return 1.0f - inv * inv * inv;
}

inline float LerpHeight(float startH, float targetH, float t01) {
    return startH + (targetH - startH) * EaseOutCubic(t01);
}

inline float CornerRadiusForHeight(float heightDip) {
    const float span = std::max(1.0f, kExpandedHeightDip - kCollapsedHeightDip);
    const float t = std::clamp((heightDip - kCollapsedHeightDip) / span, 0.0f, 1.0f);
    return kCollapsedRadiusDip + (kExpandedRadiusDip - kCollapsedRadiusDip) * t;
}

// 展开态支持 0% 全透明背景（纯悬浮桌面图标）；折叠态保底保留微弱玻璃可见度，避免小条彻底隐身。
inline float EffectivePlateOpacity(float userOpacity, bool collapsed) {
    const float op = std::clamp(userOpacity, 0.0f, 1.0f);
    return collapsed ? std::max(0.14f, op) : op;
}

inline float EffectiveShellOpacity(float userOpacity, bool collapsed) {
    const float op = std::clamp(userOpacity, 0.0f, 1.0f);
    return collapsed ? std::max(0.35f, op) : op;
}

inline HeaderLayout ComputeHeaderLayout(bool collapsed, bool hasPages, float widthDip = kWidthDip) {
    HeaderLayout h{};
    h.titleRect = RectF{kPadDip, 10.0f, 84.0f, 26.0f};
    h.countRect = RectF{102.0f, 12.0f, 62.0f, 22.0f};
    if (collapsed) {
        constexpr float kExpandW = 64.0f;
        constexpr float kExpandH = 26.0f;
        h.toggleRect = RectF{widthDip - 12.0f - kExpandW, 10.0f, kExpandW, kExpandH};
        h.expandHitMinX = std::max(h.countRect.x + h.countRect.w + 8.0f, widthDip - 96.0f);
    } else {
        constexpr float kToggleW = 26.0f;
        constexpr float kToggleH = 26.0f;
        h.toggleRect = RectF{widthDip - kPadDip - kToggleW, 10.0f, kToggleW, kToggleH};
        if (hasPages) {
            constexpr float kPageBtn = 24.0f;
            const float nextX = h.toggleRect.x - 6.0f - kPageBtn;
            const float prevX = nextX - 6.0f - kPageBtn;
            h.nextRect = RectF{nextX, 11.0f, kPageBtn, kPageBtn};
            h.prevRect = RectF{prevX, 11.0f, kPageBtn, kPageBtn};
        }
        h.expandHitMinX = widthDip;
    }
    return h;
}

}  // namespace LaunchpadWidgetLogic
