#pragma once

#include "app/Theme.h"
#include "render/CompositionHost.h"

class GraphicsDevice;

// 轻量共享毛玻璃窗口渲染底座：
// 封装 DesktopWindowTarget、HostBackdrop+GaussianBlur 圆角卡片、高斯外投影与 D2D 前景层。
// 支持 isTopmost=false 模式让 DwmRegisterThumbnail 实时窗口缩略图直接叠加绘制在毛玻璃卡片之上。
class GlassSurfaceWindow {
public:
    void Attach(HWND hwnd, CompositionHost& host, GraphicsDevice& gfx, bool targetTopmost = true);

    void ConfigureCard(float cardWidthDip, float cardHeightDip, float shadowPadDip, float cornerRadiusDip,
                       float dpiScale, const Theme& theme, float blurSigmaDip = 22.0f,
                       float tintAlphaOverride = -1.0f);

    void ConfigureFullWindow(int widthPx, int heightPx, float dpiScale, const Theme& theme,
                             float blurSigmaDip = 28.0f, float darkAlpha = 0.50f);

    void ApplyTheme(const Theme& theme, float tintAlphaOverride = -1.0f);
    // 窗口拖动期间临时关闭实时背景采样，避免 HostBackdrop 跟随移动重采样造成背景闪烁；
    // 拖动结束后恢复毛玻璃。拖动态使用高不透明度底色，视觉上更稳定。
    void SuspendBackdrop(bool suspend);
    // 调节玻璃底板（模糊背景 + 着色 + 外投影）的不透明度，保持前景图标与文字清晰可读。
    void SetPlateOpacity(float opacity);
    // 抽屉折叠/展开动画期间零重分配 GPU 裁剪高度与圆角，不触发表面 Resize 或阴影重算。
    void SetVisualClipHeight(float cardHeightDip, float cornerRadiusDip);
    // 窗口隐藏时释放离屏 GPU/D2D 表面与模糊效果，保持长驻零额外显存与极低内存。
    void ReleaseSurfaces();

    // 在前景层（位于卡片区域内，坐标系左上角为 (0,0) 物理像素）执行 D2D 绘制。
    template <typename Fn>
    void DrawForeground(Fn&& fn) {
        if (!m_host || !m_fgSurface) return;
        m_host->Draw(m_fgSurface, m_fgWidthPx, m_fgHeightPx, std::forward<Fn>(fn));
    }

    // 工具：创建常用 DirectWrite 文字格式。
    winrt::com_ptr<IDWriteTextFormat> CreateTextFormat(float sizeDip, DWRITE_FONT_WEIGHT weight,
                                                       DWRITE_TEXT_ALIGNMENT hAlign,
                                                       bool ellipsis = true) const;

    const wuc::ContainerVisual& Root() const { return m_root; }
    int WindowWidthPx() const { return m_winWidthPx; }
    int WindowHeightPx() const { return m_winHeightPx; }
    float ShadowPadPx() const { return m_shadowPadPx; }
    float CardWidthPx() const { return m_cardWidthPx; }
    float CardHeightPx() const { return m_cardHeightPx; }
    float DpiScale() const { return m_dpiScale; }

private:
    void RebuildBackdropBrush();
    void ApplyPlateOpacity();
    void RedrawShadow();

    CompositionHost* m_host = nullptr;
    GraphicsDevice* m_gfx = nullptr;
    HWND m_hwnd = nullptr;

    wuc::Desktop::DesktopWindowTarget m_target{nullptr};
    wuc::ContainerVisual m_root{nullptr};
    wuc::SpriteVisual m_shadow{nullptr};
    wuc::InsetClip m_shadowClip{nullptr};
    wuc::ContainerVisual m_plate{nullptr};
    wuc::CompositionRoundedRectangleGeometry m_clipGeometry{nullptr};
    wuc::SpriteVisual m_backdrop{nullptr};
    wuc::SpriteVisual m_tint{nullptr};
    wuc::CompositionColorBrush m_tintBrush{nullptr};
    wuc::SpriteVisual m_foreground{nullptr};

    wuc::CompositionBackdropBrush m_hostBackdrop{nullptr};
    wuc::CompositionDrawingSurface m_shadowSurface{nullptr};
    wuc::CompositionDrawingSurface m_fgSurface{nullptr};

    bool m_backdropSupported = false;
    bool m_backdropSuspended = false;
    bool m_fullWindow = false;
    Theme m_theme{};
    float m_dpiScale = 1.0f;
    float m_blurSigmaDip = 22.0f;
    float m_cornerRadiusDip = 12.0f;
    float m_tintAlphaOverride = -1.0f;
    float m_plateOpacity = 1.0f;
    float m_shadowPadPx = 0.0f;
    float m_cardWidthPx = 100.0f;
    float m_cardHeightPx = 100.0f;
    int m_winWidthPx = 100;
    int m_winHeightPx = 100;
    int m_fgWidthPx = 100;
    int m_fgHeightPx = 100;
};
