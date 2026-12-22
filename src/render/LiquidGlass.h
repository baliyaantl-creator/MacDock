#pragma once

#include <d2d1_1.h>
#include <winrt/base.h>

#include <algorithm>
#include <cmath>

// iOS 26 / macOS Tahoe 液态玻璃（Liquid Glass）共享光学渲染助手：
// • 去除生硬黑色/深灰外框线，改用对角线菲涅耳棱镜折射高光描边 + 顶部弧面光学高光 + 底部环境反光
// • 控件胶囊采用通透液态层次与悬停光晕，杜绝“线条化/线框感”
namespace LiquidGlass {

inline void DrawGlassShell(ID2D1DeviceContext* ctx, const D2D1_RECT_F& rect, float radius, bool dark,
                           float dpiScale, bool accentFocus = false, float opacityScale = 1.0f) {
    if (!ctx) return;
    const float op = std::clamp(opacityScale, 0.0f, 1.0f);
    if (op <= 0.005f) return;
    const float w = rect.right - rect.left;
    const float h = rect.bottom - rect.top;
    if (w <= 2.0f || h <= 2.0f) return;

    const float r = std::min(radius, std::min(w, h) * 0.49f);
    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(rect, r, r);

    // 1. 顶部曲面光学折射高光（Liquid Glass 镜面光泽，模拟厚玻璃顶部聚光）
    {
        const D2D1_GRADIENT_STOP sheenStops[3] = {
            {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, (dark ? 0.16f : 0.42f) * op)},
            {0.34f, D2D1::ColorF(0.92f, 0.96f, 1.0f, (dark ? 0.04f : 0.12f) * op)},
            {1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.0f)},
        };
        winrt::com_ptr<ID2D1GradientStopCollection> col;
        if (SUCCEEDED(ctx->CreateGradientStopCollection(sheenStops, 3, col.put())) && col) {
            winrt::com_ptr<ID2D1LinearGradientBrush> sheen;
            if (SUCCEEDED(ctx->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(D2D1::Point2F(rect.left, rect.top),
                                                        D2D1::Point2F(rect.left, rect.top + h * 0.62f)),
                    col.get(), sheen.put())) &&
                sheen) {
                ctx->FillRoundedRectangle(rr, sheen.get());
            }
        }
    }

    // 2. 底部柔光回弹（微弱下沿环境光，强化玻璃厚度体积感）
    {
        const D2D1_GRADIENT_STOP botStops[2] = {
            {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.0f)},
            {1.0f, D2D1::ColorF(0.84f, 0.92f, 1.0f, (dark ? 0.055f : 0.16f) * op)},
        };
        winrt::com_ptr<ID2D1GradientStopCollection> col;
        if (SUCCEEDED(ctx->CreateGradientStopCollection(botStops, 2, col.put())) && col) {
            winrt::com_ptr<ID2D1LinearGradientBrush> bot;
            if (SUCCEEDED(ctx->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(D2D1::Point2F(rect.left, rect.bottom - h * 0.28f),
                                                        D2D1::Point2F(rect.left, rect.bottom)),
                    col.get(), bot.put())) &&
                bot) {
                ctx->FillRoundedRectangle(rr, bot.get());
            }
        }
    }

    // 3. 对角线菲涅耳棱镜高光描边（左上强折射白冰高光 -> 中段通透渐变 -> 右下柔和反光，彻底无黑线！）
    const float stroke = std::max(1.0f, (accentFocus ? 1.8f : 1.15f) * dpiScale);
    const float inset = stroke * 0.55f;
    const D2D1_ROUNDED_RECT rimRR = D2D1::RoundedRect(
        D2D1::RectF(rect.left + inset, rect.top + inset, rect.right - inset, rect.bottom - inset),
        std::max(1.0f, r - inset), std::max(1.0f, r - inset));

    if (accentFocus) {
        const D2D1_GRADIENT_STOP focusStops[3] = {
            {0.0f, D2D1::ColorF(0.32f, 0.78f, 1.0f, 0.92f)},
            {0.5f, D2D1::ColorF(0.10f, 0.56f, 1.0f, 0.78f)},
            {1.0f, D2D1::ColorF(0.62f, 0.88f, 1.0f, 0.90f)},
        };
        winrt::com_ptr<ID2D1GradientStopCollection> col;
        if (SUCCEEDED(ctx->CreateGradientStopCollection(focusStops, 3, col.put())) && col) {
            winrt::com_ptr<ID2D1LinearGradientBrush> rim;
            if (SUCCEEDED(ctx->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(D2D1::Point2F(rect.left, rect.top),
                                                        D2D1::Point2F(rect.right, rect.bottom)),
                    col.get(), rim.put())) &&
                rim) {
                ctx->DrawRoundedRectangle(rimRR, rim.get(), stroke);
            }
        }
        return;
    }

    const D2D1_GRADIENT_STOP rimStops[4] = {
        {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, (dark ? 0.58f : 0.90f) * op)},
        {0.34f, D2D1::ColorF(0.88f, 0.94f, 1.0f, (dark ? 0.14f : 0.34f) * op)},
        {0.70f, D2D1::ColorF(0.86f, 0.92f, 1.0f, (dark ? 0.10f : 0.28f) * op)},
        {1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, (dark ? 0.34f : 0.72f) * op)},
    };
    winrt::com_ptr<ID2D1GradientStopCollection> col;
    if (SUCCEEDED(ctx->CreateGradientStopCollection(rimStops, 4, col.put())) && col) {
        winrt::com_ptr<ID2D1LinearGradientBrush> rim;
        if (SUCCEEDED(ctx->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(rect.left, rect.top),
                                                    D2D1::Point2F(rect.right, rect.bottom)),
                col.get(), rim.put())) &&
            rim) {
            ctx->DrawRoundedRectangle(rimRR, rim.get(), stroke);
        }
    }
}

// 液态玻璃交互胶囊/卡片：无生硬边框线，依靠柔和通透层次 + 顶部光学高光 + 悬停辉光提供触感反馈
inline void DrawGlassPill(ID2D1DeviceContext* ctx, const D2D1_RECT_F& rect, float radius, bool hovered,
                          bool active, D2D1_COLOR_F accent, bool dark, float dpiScale) {
    if (!ctx) return;
    const float w = rect.right - rect.left;
    const float h = rect.bottom - rect.top;
    if (w <= 2.0f || h <= 2.0f) return;
    const float r = std::min(radius, std::min(w, h) * 0.5f);
    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(rect, r, r);

    if (active) {
        const D2D1_COLOR_F topCol =
            D2D1::ColorF(std::min(1.0f, accent.r * 1.18f + 0.08f),
                         std::min(1.0f, accent.g * 1.16f + 0.08f),
                         std::min(1.0f, accent.b * 1.12f + 0.06f), hovered ? 0.98f : 0.92f);
        const D2D1_COLOR_F botCol = D2D1::ColorF(accent.r * 0.88f, accent.g * 0.88f, accent.b * 0.94f,
                                                 hovered ? 0.96f : 0.88f);
        const D2D1_GRADIENT_STOP stops[2] = {{0.0f, topCol}, {1.0f, botCol}};
        winrt::com_ptr<ID2D1GradientStopCollection> col;
        winrt::com_ptr<ID2D1LinearGradientBrush> fill;
        if (SUCCEEDED(ctx->CreateGradientStopCollection(stops, 2, col.put())) &&
            SUCCEEDED(ctx->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(rect.left, rect.top),
                                                    D2D1::Point2F(rect.left, rect.bottom)),
                col.get(), fill.put()))) {
            ctx->FillRoundedRectangle(rr, fill.get());
        }
    } else {
        const float topA = dark ? (hovered ? 0.24f : 0.13f) : (hovered ? 0.72f : 0.46f);
        const float botA = dark ? (hovered ? 0.14f : 0.065f) : (hovered ? 0.50f : 0.28f);
        const D2D1_GRADIENT_STOP stops[2] = {
            {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, topA)},
            {1.0f, D2D1::ColorF(dark ? 0.85f : 0.96f, dark ? 0.90f : 0.98f, 1.0f, botA)},
        };
        winrt::com_ptr<ID2D1GradientStopCollection> col;
        winrt::com_ptr<ID2D1LinearGradientBrush> fill;
        if (SUCCEEDED(ctx->CreateGradientStopCollection(stops, 2, col.put())) &&
            SUCCEEDED(ctx->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(rect.left, rect.top),
                                                    D2D1::Point2F(rect.left, rect.bottom)),
                col.get(), fill.put()))) {
            ctx->FillRoundedRectangle(rr, fill.get());
        }
    }

    // 悬停或激活时的极细折射光边（非线框，仅呈现玻璃受光反射）
    const float rimAlpha = active ? 0.44f : (hovered ? (dark ? 0.44f : 0.82f) : (dark ? 0.18f : 0.48f));
    const D2D1_GRADIENT_STOP rStops[3] = {
        {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, rimAlpha)},
        {0.55f, D2D1::ColorF(1.0f, 1.0f, 1.0f, rimAlpha * 0.22f)},
        {1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, rimAlpha * 0.52f)},
    };
    winrt::com_ptr<ID2D1GradientStopCollection> rCol;
    winrt::com_ptr<ID2D1LinearGradientBrush> rim;
    if (SUCCEEDED(ctx->CreateGradientStopCollection(rStops, 3, rCol.put())) &&
        SUCCEEDED(ctx->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(rect.left, rect.top),
                                                D2D1::Point2F(rect.right, rect.bottom)),
            rCol.get(), rim.put()))) {
        const float sw = std::max(0.85f, (hovered ? 1.15f : 0.85f) * dpiScale);
        const float ins = sw * 0.5f;
        ctx->DrawRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(rect.left + ins, rect.top + ins, rect.right - ins, rect.bottom - ins),
                              std::max(1.0f, r - ins), std::max(1.0f, r - ins)),
            rim.get(), sw);
    }
}

// 内部柔和分组容器（用于卡片分组，仅柔和玻璃叠层，绝无死板线条边框）
inline void DrawGlassCard(ID2D1DeviceContext* ctx, const D2D1_RECT_F& rect, float radius, bool hovered,
                          bool dark, float dpiScale) {
    DrawGlassPill(ctx, rect, radius, hovered, false, D2D1::ColorF(0, 0, 0, 0), dark, dpiScale);
}

// 液态玻璃圆球交互按钮（用于控制中心 / 音乐控台等圆形按钮）
inline void DrawGlassOrb(ID2D1DeviceContext* ctx, float cx, float cy, float radius, bool hovered, bool active,
                         D2D1_COLOR_F accent, bool dark, float dpiScale) {
    if (!ctx || radius <= 1.0f) return;
    const D2D1_ELLIPSE el = D2D1::Ellipse(D2D1::Point2F(cx, cy), radius, radius);
    if (active) {
        const D2D1_GRADIENT_STOP stops[2] = {
            {0.0f, D2D1::ColorF(std::min(1.0f, accent.r * 1.18f + 0.08f),
                                std::min(1.0f, accent.g * 1.18f + 0.08f),
                                std::min(1.0f, accent.b * 1.14f + 0.06f), 0.98f)},
            {1.0f, D2D1::ColorF(accent.r * 0.86f, accent.g * 0.86f, accent.b * 0.92f, 0.92f)},
        };
        winrt::com_ptr<ID2D1GradientStopCollection> col;
        winrt::com_ptr<ID2D1LinearGradientBrush> b;
        if (SUCCEEDED(ctx->CreateGradientStopCollection(stops, 2, col.put())) &&
            SUCCEEDED(ctx->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(cx, cy - radius),
                                                    D2D1::Point2F(cx, cy + radius)),
                col.get(), b.put()))) {
            ctx->FillEllipse(el, b.get());
        }
    } else {
        const float topA = dark ? (hovered ? 0.28f : 0.16f) : (hovered ? 0.76f : 0.50f);
        const float botA = dark ? (hovered ? 0.15f : 0.08f) : (hovered ? 0.52f : 0.30f);
        const D2D1_GRADIENT_STOP stops[2] = {
            {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, topA)},
            {1.0f, D2D1::ColorF(0.90f, 0.94f, 1.0f, botA)},
        };
        winrt::com_ptr<ID2D1GradientStopCollection> col;
        winrt::com_ptr<ID2D1LinearGradientBrush> b;
        if (SUCCEEDED(ctx->CreateGradientStopCollection(stops, 2, col.put())) &&
            SUCCEEDED(ctx->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(cx, cy - radius),
                                                    D2D1::Point2F(cx, cy + radius)),
                col.get(), b.put()))) {
            ctx->FillEllipse(el, b.get());
        }
    }

    const float rimA = active ? 0.48f : (hovered ? (dark ? 0.48f : 0.84f) : (dark ? 0.22f : 0.56f));
    const D2D1_GRADIENT_STOP rStops[3] = {
        {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, rimA)},
        {0.55f, D2D1::ColorF(1.0f, 1.0f, 1.0f, rimA * 0.20f)},
        {1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, rimA * 0.48f)},
    };
    winrt::com_ptr<ID2D1GradientStopCollection> rCol;
    winrt::com_ptr<ID2D1LinearGradientBrush> rim;
    if (SUCCEEDED(ctx->CreateGradientStopCollection(rStops, 3, rCol.put())) &&
        SUCCEEDED(ctx->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(cx - radius, cy - radius),
                                                D2D1::Point2F(cx + radius, cy + radius)),
            rCol.get(), rim.put()))) {
        ctx->DrawEllipse(el, rim.get(), std::max(0.85f, 1.0f * dpiScale));
    }
}

}  // namespace LiquidGlass
