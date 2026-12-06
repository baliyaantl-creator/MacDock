#include "pch.h"

#include "core/MathUtil.h"
#include "dock/StackPopupWindow.h"
#include "render/CompositionHost.h"
#include "render/GraphicsDevice.h"
#include "render/LiquidGlass.h"
#include "shell/Launcher.h"

namespace {

constexpr wchar_t kStackClass[] = L"MacDockStackPopup";
constexpr float kShadowPad = 14.0f;
constexpr float kPad = 14.0f;
constexpr float kCellW = 86.0f;
constexpr float kCellH = 84.0f;
constexpr float kGap = 8.0f;
constexpr float kHeaderH = 30.0f;
constexpr float kFooterH = 32.0f;

}  // namespace

StackPopupWindow::~StackPopupWindow() {
    if (m_hwnd) DestroyWindow(m_hwnd);
}

void StackPopupWindow::Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx) {
    m_gfx = &gfx;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = &StackPopupWindow::WndProc;
    wc.lpszClassName = kStackClass;
    RegisterClassExW(&wc);

    m_hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kStackClass,
                             L"MacDockStack", WS_POPUP, 0, 0, 100, 100, nullptr, nullptr, hInst, this);
    if (!m_hwnd) winrt::throw_last_error();

    m_glass.Attach(m_hwnd, host, gfx, true);
}

void StackPopupWindow::LoadFolderEntries(const std::wstring& folderPath) {
    m_entries.clear();
    std::error_code ec;
    if (!std::filesystem::exists(folderPath, ec)) return;

    struct RawEntry {
        std::wstring name;
        std::wstring path;
        std::filesystem::file_time_type mtime;
    };
    std::vector<RawEntry> raw;
    for (const auto& entry : std::filesystem::directory_iterator(folderPath, ec)) {
        const auto name = entry.path().filename().wstring();
        if (name.empty() || name[0] == L'.') continue;
        if (_wcsicmp(name.c_str(), L"desktop.ini") == 0) continue;
        std::error_code tec;
        auto mt = entry.last_write_time(tec);
        raw.push_back({name, entry.path().wstring(), mt});
        if (raw.size() >= 64) break;
    }

    // 按修改时间倒序排列，最新文件排在最前（与 macOS「下载」堆栈一致）
    std::sort(raw.begin(), raw.end(), [](const RawEntry& a, const RawEntry& b) { return a.mtime > b.mtime; });
    if (raw.size() > 16) raw.resize(16);

    const int iconPx = static_cast<int>(std::ceil(44.0f * m_dpiScale));
    m_entries.reserve(raw.size());
    for (const auto& r : raw) {
        FileItem item;
        item.name = r.name;
        item.fullPath = r.path;
        item.icon = IconExtractor::Extract(r.path, std::clamp(iconPx, 64, 128));
        m_entries.push_back(std::move(item));
    }
}

void StackPopupWindow::Show(const std::wstring& folderPath, const std::wstring& title, int anchorScreenX,
                            int anchorScreenY, const Theme& theme, float dpiScale) {
    if (!m_hwnd) return;
    m_folderPath = folderPath;
    m_title = title;
    m_theme = theme;
    m_dpiScale = std::max(1.0f, dpiScale);
    m_hoverIndex = -1;
    m_hoverFooter = false;

    LoadFolderEntries(folderPath);

    const size_t n = m_entries.size();
    const int cols = (n == 0) ? 3 : static_cast<int>(std::min<size_t>(4, std::max<size_t>(2, n)));
    const int rows = (n == 0) ? 1 : static_cast<int>((n + cols - 1) / cols);

    for (size_t i = 0; i < n; ++i) {
        const int r = static_cast<int>(i) / cols;
        const int c = static_cast<int>(i) % cols;
        m_entries[i].xDip = kPad + static_cast<float>(c) * (kCellW + kGap);
        m_entries[i].yDip = kPad + kHeaderH + static_cast<float>(r) * (kCellH + kGap);
        m_entries[i].wDip = kCellW;
        m_entries[i].hDip = kCellH;
    }

    const float gridW = static_cast<float>(cols) * kCellW + static_cast<float>(cols - 1) * kGap;
    const float gridH = static_cast<float>(rows) * kCellH + static_cast<float>(rows - 1) * kGap;
    const float panelW = std::max(260.0f, gridW + kPad * 2.0f);
    m_footerTopDip = kPad + kHeaderH + gridH + 10.0f;
    const float panelH = m_footerTopDip + kFooterH + 8.0f;

    m_glass.ConfigureCard(panelW, panelH, kShadowPad, 20.0f, m_dpiScale, m_theme, 30.0f,
                          m_theme.dark ? 0.36f : 0.48f);
    m_titleFmt = m_glass.CreateTextFormat(13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING);
    m_itemFmt = m_glass.CreateTextFormat(11.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER);

    const int winW = m_glass.WindowWidthPx();
    const int winH = m_glass.WindowHeightPx();
    const int padPx = static_cast<int>(m_glass.ShadowPadPx());

    HMONITOR mon = MonitorFromPoint(POINT{anchorScreenX, anchorScreenY}, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);

    const int margin = static_cast<int>(8.0f * m_dpiScale);
    int left = anchorScreenX - winW / 2;
    int top = anchorScreenY - static_cast<int>(m_glass.CardHeightPx() + padPx) - static_cast<int>(10.0f * m_dpiScale);
    left = std::clamp(left, static_cast<int>(mi.rcMonitor.left + margin - padPx),
                      static_cast<int>(mi.rcMonitor.right - margin - m_glass.CardWidthPx() - padPx));
    top = std::clamp(top, static_cast<int>(mi.rcMonitor.top + margin - padPx),
                     static_cast<int>(mi.rcMonitor.bottom - margin - m_glass.CardHeightPx() - padPx));

    Redraw();
    SetWindowPos(m_hwnd, HWND_TOPMOST, left, top, winW, winH, SWP_SHOWWINDOW);
    SetForegroundWindow(m_hwnd);
    m_visible = true;
}

void StackPopupWindow::Hide() {
    if (!m_visible) return;
    m_visible = false;
    m_entries.clear();
    ShowWindow(m_hwnd, SW_HIDE);
}

void StackPopupWindow::Redraw() {
    const float s = m_dpiScale;
    const float wPx = m_glass.CardWidthPx();
    const float hPx = m_glass.CardHeightPx();
    const float line = std::max(1.0f, std::round(1.0f * s));
    const float rPx = std::round(20.0f * s);
    const bool dark = m_theme.dark;

    m_glass.DrawForeground([&](ID2D1DeviceContext* ctx) {
        ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

        auto makeBrush = [&](D2D1_COLOR_F col) {
            winrt::com_ptr<ID2D1SolidColorBrush> br;
            ctx->CreateSolidColorBrush(col, br.put());
            return br;
        };

        auto outerBr = makeBrush(m_theme.outerBorder.ToD2D());
        auto innerBr = makeBrush(m_theme.innerTop.ToD2D());
        auto sepBr = makeBrush(m_theme.separator.ToD2D());
        auto textBr = makeBrush(m_theme.tooltipText.ToD2D());
        auto subBr = makeBrush(dark ? D2D1::ColorF(1, 1, 1, 0.55f) : D2D1::ColorF(0, 0, 0, 0.55f));
        auto hoverBr = makeBrush(dark ? D2D1::ColorF(1, 1, 1, 0.14f) : D2D1::ColorF(0, 0, 0, 0.08f));
        auto accentBr = makeBrush(D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.88f));
        auto whiteBr = makeBrush(D2D1::ColorF(1, 1, 1, 1));

        LiquidGlass::DrawGlassShell(ctx, D2D1::RectF(0.0f, 0.0f, wPx, hPx), rPx, dark, s);

        if (m_titleFmt) {
            ctx->DrawTextW(m_title.c_str(), static_cast<UINT32>(m_title.size()), m_titleFmt.get(),
                           D2D1::RectF(kPad * s, 8.0f * s, wPx - kPad * s, (8.0f + kHeaderH) * s),
                           textBr.get());
        }

        if (m_entries.empty() && m_itemFmt) {
            ctx->DrawTextW(L"文件夹为空", 5, m_itemFmt.get(),
                           D2D1::RectF(kPad * s, (kPad + kHeaderH) * s, wPx - kPad * s, m_footerTopDip * s),
                           subBr.get());
        } else {
            const auto bmpProps = D2D1::BitmapProperties1(
                D2D1_BITMAP_OPTIONS_NONE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));

            for (size_t i = 0; i < m_entries.size(); ++i) {
                const auto& e = m_entries[i];
                const bool hovered = (static_cast<int>(i) == m_hoverIndex);
                if (hovered) {
                    ctx->FillRoundedRectangle(
                        D2D1::RoundedRect(D2D1::RectF(e.xDip * s, e.yDip * s, (e.xDip + e.wDip) * s,
                                                      (e.yDip + e.hDip) * s),
                                          8.0f * s, 8.0f * s),
                        hoverBr.get());
                }

                if (!e.icon.Empty()) {
                    winrt::com_ptr<ID2D1Bitmap1> bmp;
                    if (SUCCEEDED(ctx->CreateBitmap(
                            D2D1::SizeU(static_cast<UINT32>(e.icon.width), static_cast<UINT32>(e.icon.height)),
                            e.icon.bgra.data(), static_cast<UINT32>(e.icon.width) * 4, bmpProps, bmp.put())) &&
                        bmp) {
                        const float iconSz = 44.0f * s;
                        const float ix = (e.xDip + (e.wDip - 44.0f) * 0.5f) * s;
                        const float iy = (e.yDip + 8.0f) * s;
                        const D2D1_RECT_F dst{ix, iy, ix + iconSz, iy + iconSz};
                        ctx->DrawBitmap(bmp.get(), &dst, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                    }
                }

                if (m_itemFmt) {
                    ctx->DrawTextW(e.name.c_str(), static_cast<UINT32>(e.name.size()), m_itemFmt.get(),
                                   D2D1::RectF((e.xDip + 4.0f) * s, (e.yDip + 56.0f) * s,
                                               (e.xDip + e.wDip - 4.0f) * s, (e.yDip + e.hDip - 2.0f) * s),
                                   textBr.get());
                }
            }
        }

        // 底部「在资源管理器中打开」栏
        const float lineY = std::round(m_footerTopDip * s) + 0.5f;
        ctx->DrawLine(D2D1::Point2F(kPad * s, lineY), D2D1::Point2F(wPx - kPad * s, lineY), sepBr.get(), line);

        const D2D1_RECT_F footRect{kPad * s, (m_footerTopDip + 4.0f) * s, wPx - kPad * s,
                                   (m_footerTopDip + kFooterH) * s};
        if (m_hoverFooter) {
            ctx->FillRoundedRectangle(D2D1::RoundedRect(footRect, 7.0f * s, 7.0f * s), accentBr.get());
        }
        if (m_itemFmt) {
            ctx->DrawTextW(L"在资源管理器中打开", 9, m_itemFmt.get(), footRect,
                           m_hoverFooter ? whiteBr.get() : textBr.get());
        }
    });
}

int StackPopupWindow::HitTest(float lx, float ly, bool& outFooter) const {
    outFooter = (ly >= m_footerTopDip && ly <= m_footerTopDip + kFooterH && lx >= kPad &&
                 lx <= m_glass.CardWidthPx() / m_dpiScale - kPad);
    if (outFooter) return -1;

    for (size_t i = 0; i < m_entries.size(); ++i) {
        const auto& e = m_entries[i];
        if (lx >= e.xDip && lx <= e.xDip + e.wDip && ly >= e.yDip && ly <= e.yDip + e.hDip) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

LRESULT CALLBACK StackPopupWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    StackPopupWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<StackPopupWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<StackPopupWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleMessage(hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT StackPopupWindow::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE) Hide();
            return 0;

        case WM_MOUSEMOVE: {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - kShadowPad;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - kShadowPad;
            bool footer = false;
            const int hit = HitTest(lx, ly, footer);
            if (hit != m_hoverIndex || footer != m_hoverFooter) {
                m_hoverIndex = hit;
                m_hoverFooter = footer;
                Redraw();
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            if (m_hoverIndex != -1 || m_hoverFooter) {
                m_hoverIndex = -1;
                m_hoverFooter = false;
                Redraw();
            }
            return 0;

        case WM_LBUTTONUP: {
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - kShadowPad;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - kShadowPad;
            bool footer = false;
            const int hit = HitTest(lx, ly, footer);
            const std::wstring folder = m_folderPath;
            std::wstring chosen;
            if (hit >= 0 && static_cast<size_t>(hit) < m_entries.size()) {
                chosen = m_entries[hit].fullPath;
            }
            Hide();
            if (footer) {
                Launcher::LaunchAsync(folder);
            } else if (!chosen.empty()) {
                Launcher::LaunchAsync(chosen);
            }
            return 0;
        }

        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) {
                Hide();
                return 0;
            }
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
