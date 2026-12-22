#include "pch.h"

#include "core/MathUtil.h"
#include "render/BackdropEffects.h"
#include "render/CompositionHost.h"
#include "render/GlassSurfaceWindow.h"
#include "render/GraphicsDevice.h"

#ifndef DWMWA_USE_HOSTBACKDROPBRUSH
#define DWMWA_USE_HOSTBACKDROPBRUSH 17
#endif

void GlassSurfaceWindow::Attach(HWND hwnd, CompositionHost& host, GraphicsDevice& gfx,
                                bool targetTopmost) {
    m_hwnd = hwnd;
    m_host = &host;
    m_gfx = &gfx;

    const BOOL enableBackdrop = TRUE;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_HOSTBACKDROPBRUSH, &enableBackdrop, sizeof(enableBackdrop));

    const auto& c = host.GetCompositor();
    const auto desktopInterop = c.as<ABI::Windows::UI::Composition::Desktop::ICompositorDesktopInterop>();
    winrt::check_hresult(desktopInterop->CreateDesktopWindowTarget(
        hwnd, targetTopmost ? TRUE : FALSE,
        reinterpret_cast<ABI::Windows::UI::Composition::Desktop::IDesktopWindowTarget**>(
            winrt::put_abi(m_target))));

    m_root = c.CreateContainerVisual();
    m_root.RelativeSizeAdjustment({1.0f, 1.0f});
    m_target.Root(m_root);

    m_shadow = c.CreateSpriteVisual();
    m_shadowClip = c.CreateInsetClip();
    m_shadow.Clip(m_shadowClip);
    m_plate = c.CreateContainerVisual();
    m_clipGeometry = c.CreateRoundedRectangleGeometry();
    m_plate.Clip(c.CreateGeometricClip(m_clipGeometry));

    m_backdrop = c.CreateSpriteVisual();
    m_backdrop.RelativeSizeAdjustment({1.0f, 1.0f});
    try {
        m_hostBackdrop = c.CreateHostBackdropBrush();
        m_backdropSupported = true;
    } catch (const winrt::hresult_error&) {
        m_backdropSupported = false;
    }

    m_tintBrush = c.CreateColorBrush();
    m_tint = c.CreateSpriteVisual();
    m_tint.RelativeSizeAdjustment({1.0f, 1.0f});
    m_tint.Brush(m_tintBrush);

    m_plate.Children().InsertAtTop(m_backdrop);
    m_plate.Children().InsertAtTop(m_tint);

    m_foreground = c.CreateSpriteVisual();
    m_foreground.Clip(c.CreateGeometricClip(m_clipGeometry));

    m_root.Children().InsertAtTop(m_shadow);
    m_root.Children().InsertAtTop(m_plate);
    m_root.Children().InsertAtTop(m_foreground);
}

void GlassSurfaceWindow::ConfigureCard(float cardWidthDip, float cardHeightDip, float shadowPadDip,
                                       float cornerRadiusDip, float dpiScale, const Theme& theme,
                                       float blurSigmaDip, float tintAlphaOverride) {
    m_fullWindow = false;
    m_dpiScale = std::max(1.0f, dpiScale);
    m_theme = theme;
    m_blurSigmaDip = blurSigmaDip;
    m_cornerRadiusDip = cornerRadiusDip;
    m_tintAlphaOverride = tintAlphaOverride;

    m_shadowPadPx = std::round(shadowPadDip * m_dpiScale);
    m_cardWidthPx = std::max(1.0f, std::round(cardWidthDip * m_dpiScale));
    m_cardHeightPx = std::max(1.0f, std::round(cardHeightDip * m_dpiScale));
    m_winWidthPx = static_cast<int>(m_cardWidthPx + m_shadowPadPx * 2.0f);
    m_winHeightPx = static_cast<int>(m_cardHeightPx + m_shadowPadPx * 2.0f);
    m_fgWidthPx = static_cast<int>(m_cardWidthPx);
    m_fgHeightPx = static_cast<int>(m_cardHeightPx);

    const float rPx = std::round(cornerRadiusDip * m_dpiScale);
    m_clipGeometry.CornerRadius({rPx, rPx});
    m_clipGeometry.Size({m_cardWidthPx, m_cardHeightPx});

    m_plate.Offset({m_shadowPadPx, m_shadowPadPx, 0.0f});
    m_plate.Size({m_cardWidthPx, m_cardHeightPx});

    m_shadow.IsVisible(m_shadowPadPx > 0.5f);
    m_shadow.Offset({0.0f, 0.0f, 0.0f});
    m_shadow.Size({static_cast<float>(m_winWidthPx), static_cast<float>(m_winHeightPx)});
    if (m_shadowClip) m_shadowClip.BottomInset(0.0f);

    m_foreground.Offset({m_shadowPadPx, m_shadowPadPx, 0.0f});
    m_foreground.Size({m_cardWidthPx, m_cardHeightPx});

    if (!m_fgSurface) {
        m_fgSurface = m_host->CreateDrawingSurface(m_fgWidthPx, m_fgHeightPx);
        auto b = m_host->GetCompositor().CreateSurfaceBrush(m_fgSurface);
        b.Stretch(wuc::CompositionStretch::Fill);
        m_foreground.Brush(b);
    } else {
        m_fgSurface.Resize({m_fgWidthPx, m_fgHeightPx});
    }

    RebuildBackdropBrush();
    if (m_shadowPadPx > 0.5f) RedrawShadow();
}

void GlassSurfaceWindow::ConfigureFullWindow(int widthPx, int heightPx, float dpiScale, const Theme& theme,
                                             float blurSigmaDip, float darkAlpha) {
    m_fullWindow = true;
    m_dpiScale = std::max(1.0f, dpiScale);
    m_theme = theme;
    m_blurSigmaDip = blurSigmaDip;
    m_cornerRadiusDip = 0.0f;
    m_tintAlphaOverride = darkAlpha;

    m_shadowPadPx = 0.0f;
    m_winWidthPx = std::max(1, widthPx);
    m_winHeightPx = std::max(1, heightPx);
    m_cardWidthPx = static_cast<float>(m_winWidthPx);
    m_cardHeightPx = static_cast<float>(m_winHeightPx);
    m_fgWidthPx = m_winWidthPx;
    m_fgHeightPx = m_winHeightPx;

    m_clipGeometry.CornerRadius({0.0f, 0.0f});
    m_clipGeometry.Size({m_cardWidthPx, m_cardHeightPx});
    m_plate.Offset({0.0f, 0.0f, 0.0f});
    m_plate.Size({m_cardWidthPx, m_cardHeightPx});
    m_shadow.IsVisible(false);
    if (m_shadowClip) m_shadowClip.BottomInset(0.0f);
    m_foreground.Offset({0.0f, 0.0f, 0.0f});
    m_foreground.Size({m_cardWidthPx, m_cardHeightPx});

    if (!m_fgSurface) {
        m_fgSurface = m_host->CreateDrawingSurface(m_fgWidthPx, m_fgHeightPx);
        auto b = m_host->GetCompositor().CreateSurfaceBrush(m_fgSurface);
        b.Stretch(wuc::CompositionStretch::Fill);
        m_foreground.Brush(b);
    } else {
        m_fgSurface.Resize({m_fgWidthPx, m_fgHeightPx});
    }

    RebuildBackdropBrush();
}

void GlassSurfaceWindow::ApplyTheme(const Theme& theme, float tintAlphaOverride) {
    m_theme = theme;
    if (tintAlphaOverride >= 0.0f) m_tintAlphaOverride = tintAlphaOverride;
    RebuildBackdropBrush();
    if (!m_fullWindow && m_shadowPadPx > 0.5f) RedrawShadow();
}

void GlassSurfaceWindow::SuspendBackdrop(bool suspend) {
    if (m_backdropSuspended == suspend) return;
    m_backdropSuspended = suspend;
    RebuildBackdropBrush();
}

void GlassSurfaceWindow::SetPlateOpacity(float opacity) {
    m_plateOpacity = mathx::Clamp(opacity, 0.0f, 1.0f);
    ApplyPlateOpacity();
}

void GlassSurfaceWindow::SetVisualClipHeight(float cardHeightDip, float cornerRadiusDip) {
    if (m_fullWindow) return;
    const float clampedH = std::clamp(std::round(cardHeightDip * m_dpiScale), 1.0f, m_cardHeightPx);
    const float rPx = std::min(std::round(cornerRadiusDip * m_dpiScale), clampedH * 0.49f);
    if (m_clipGeometry) {
        m_clipGeometry.CornerRadius({rPx, rPx});
        m_clipGeometry.Size({m_cardWidthPx, clampedH});
    }
    if (m_shadowClip) {
        m_shadowClip.BottomInset(std::max(0.0f, m_cardHeightPx - clampedH));
    }
}

void GlassSurfaceWindow::ApplyPlateOpacity() {
    if (m_backdrop) {
        const bool glass =
            m_backdropSupported && m_theme.transparency && m_hostBackdrop && !m_backdropSuspended;
        m_backdrop.IsVisible(glass && m_plateOpacity > 0.01f);
        m_backdrop.Opacity(m_plateOpacity);
    }
    if (m_tint) m_tint.Opacity(m_plateOpacity);
    if (m_shadow) m_shadow.Opacity(m_plateOpacity);
}

void GlassSurfaceWindow::ReleaseSurfaces() {
    if (m_foreground) m_foreground.Brush(nullptr);
    if (m_shadow) m_shadow.Brush(nullptr);
    if (m_backdrop) m_backdrop.Brush(nullptr);
    m_fgSurface = nullptr;
    m_shadowSurface = nullptr;
}

void GlassSurfaceWindow::RebuildBackdropBrush() {
    if (!m_host || !m_backdrop) return;
    const bool glass = m_backdropSupported && m_theme.transparency && m_hostBackdrop && !m_backdropSuspended;
    m_backdrop.IsVisible(glass);
    if (glass) {
        try {
            m_backdrop.Brush(RenderFx::CreateFrostedBackdropBrush(
                m_host->GetCompositor(), m_hostBackdrop, std::max(24.0f, m_blurSigmaDip) * m_dpiScale, 1.94f));
        } catch (const winrt::hresult_error&) {
            m_backdrop.IsVisible(false);
        }
    }

    if (m_fullWindow) {
        const auto a = static_cast<uint8_t>(std::lround(mathx::Clamp(m_tintAlphaOverride, 0.12f, 0.88f) * 255.0f));
        const RgbaColor ft = m_theme.dark ? RgbaColor{14, 18, 28, a} : RgbaColor{242, 246, 254, a};
        m_tintBrush.Color(ft.ToWinRT());
        return;
    }

    uint8_t alpha = glass ? (m_theme.dark ? 112 : 138) : 238;
    if (m_tintAlphaOverride >= 0.0f) {
        alpha = static_cast<uint8_t>(std::lround(mathx::Clamp(m_tintAlphaOverride, 0.05f, 0.96f) * 255.0f));
    }
    const RgbaColor tint = m_theme.dark ? RgbaColor{18, 22, 32, alpha} : RgbaColor{246, 250, 255, alpha};
    m_tintBrush.Color(tint.ToWinRT());
    ApplyPlateOpacity();
}

void GlassSurfaceWindow::RedrawShadow() {
    if (!m_host || !m_gfx || m_winWidthPx <= 0 || m_winHeightPx <= 0) return;

    if (!m_shadowSurface) {
        m_shadowSurface = m_host->CreateDrawingSurface(m_winWidthPx, m_winHeightPx);
        auto b = m_host->GetCompositor().CreateSurfaceBrush(m_shadowSurface);
        b.Stretch(wuc::CompositionStretch::Fill);
        m_shadow.Brush(b);
    } else {
        m_shadowSurface.Resize({m_winWidthPx, m_winHeightPx});
    }

    const float rPx = std::round(m_cornerRadiusDip * m_dpiScale);
    winrt::com_ptr<ID2D1CommandList> cmd;
    if (auto* resCtx = m_gfx->ResourceContext()) {
        if (SUCCEEDED(resCtx->CreateCommandList(cmd.put())) && cmd) {
            resCtx->SetTarget(cmd.get());
            resCtx->BeginDraw();
            resCtx->Clear(D2D1::ColorF(0, 0, 0, 0));
            winrt::com_ptr<ID2D1SolidColorBrush> black;
            resCtx->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 1), black.put());
            resCtx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(m_shadowPadPx, m_shadowPadPx, m_shadowPadPx + m_cardWidthPx,
                                              m_shadowPadPx + m_cardHeightPx),
                                  rPx, rPx),
                black.get());
            resCtx->EndDraw();
            resCtx->SetTarget(nullptr);
            cmd->Close();
        }
    }

    const float alpha = m_theme.dark ? 0.50f : 0.24f;
    m_host->Draw(m_shadowSurface, m_winWidthPx, m_winHeightPx, [&](ID2D1DeviceContext* ctx) {
        if (!cmd) return;
        winrt::com_ptr<ID2D1Effect> fx;
        if (SUCCEEDED(ctx->CreateEffect(CLSID_D2D1Shadow, fx.put())) && fx) {
            fx->SetInput(0, cmd.get());
            fx->SetValue(D2D1_SHADOW_PROP_BLUR_STANDARD_DEVIATION, 4.8f * m_dpiScale);
            fx->SetValue(D2D1_SHADOW_PROP_COLOR, D2D1::Vector4F(0.0f, 0.0f, 0.0f, alpha));
            fx->SetValue(D2D1_SHADOW_PROP_OPTIMIZATION, D2D1_SHADOW_OPTIMIZATION_BALANCED);
            ctx->DrawImage(fx.get(), D2D1::Point2F(0.0f, 2.2f * m_dpiScale));
        }
    });
}

winrt::com_ptr<IDWriteTextFormat> GlassSurfaceWindow::CreateTextFormat(float sizeDip,
                                                                       DWRITE_FONT_WEIGHT weight,
                                                                       DWRITE_TEXT_ALIGNMENT hAlign,
                                                                       bool ellipsis) const {
    winrt::com_ptr<IDWriteTextFormat> fmt;
    if (!m_gfx || !m_gfx->DWriteFactory()) return fmt;

    m_gfx->DWriteFactory()->CreateTextFormat(L"Microsoft YaHei UI", nullptr, weight,
                                             DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                             sizeDip * m_dpiScale, L"", fmt.put());
    if (fmt) {
        fmt->SetTextAlignment(hAlign);
        fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        if (ellipsis) {
            winrt::com_ptr<IDWriteInlineObject> sign;
            if (SUCCEEDED(m_gfx->DWriteFactory()->CreateEllipsisTrimmingSign(fmt.get(), sign.put()))) {
                DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                fmt->SetTrimming(&trim, sign.get());
            }
        }
    }
    return fmt;
}
