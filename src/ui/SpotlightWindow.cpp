#include "pch.h"

#include "core/MathUtil.h"
#include "core/StringUtil.h"
#include "render/CompositionHost.h"
#include "render/GraphicsDevice.h"
#include "shell/AppResolver.h"
#include "shell/Launcher.h"
#include "shell/SystemAudio.h"
#include "shell/SystemControl.h"
#include "ui/MacAppIcons.h"
#include "ui/MacIcons.h"
#include "ui/SpotlightWindow.h"

#ifndef DWMWA_USE_HOSTBACKDROPBRUSH
#define DWMWA_USE_HOSTBACKDROPBRUSH 17
#endif

namespace {

constexpr wchar_t kSpotlightClass[] = L"MacDockSpotlightWindow";
constexpr float kSpotW = 592.0f;
constexpr float kShadowPad = 16.0f;

// 轻量递归下降四则运算解析器（支持 +, -, *, /, %, 括号与小数）
struct MathParser {
    const std::wstring& s;
    size_t pos = 0;
    bool ok = true;
    bool hasOperator = false;

    void SkipWs() {
        while (pos < s.size() && (s[pos] == L' ' || s[pos] == L'\t')) ++pos;
    }

    double ParseExpr() {
        double v = ParseTerm();
        while (ok) {
            SkipWs();
            if (pos < s.size() && (s[pos] == L'+' || s[pos] == L'-')) {
                const wchar_t op = s[pos++];
                hasOperator = true;
                const double r = ParseTerm();
                v = (op == L'+') ? (v + r) : (v - r);
            } else {
                break;
            }
        }
        return v;
    }

    double ParseTerm() {
        double v = ParseFactor();
        while (ok) {
            SkipWs();
            if (pos < s.size() && (s[pos] == L'*' || s[pos] == L'/' || s[pos] == L'%' ||
                                   s[pos] == L'×' || s[pos] == L'÷')) {
                const wchar_t op = s[pos++];
                hasOperator = true;
                const double r = ParseFactor();
                if (op == L'*' || op == L'×') v *= r;
                else if (op == L'/' || op == L'÷') {
                    if (std::fabs(r) < 1e-12) {
                        ok = false;
                        return 0.0;
                    }
                    v /= r;
                } else {
                    if (std::fabs(r) < 1e-12) {
                        ok = false;
                        return 0.0;
                    }
                    v = std::fmod(v, r);
                }
            } else {
                break;
            }
        }
        return v;
    }

    double ParseFactor() {
        SkipWs();
        if (pos >= s.size()) {
            ok = false;
            return 0.0;
        }
        if (s[pos] == L'+') {
            ++pos;
            return ParseFactor();
        }
        if (s[pos] == L'-') {
            ++pos;
            hasOperator = true;
            return -ParseFactor();
        }
        if (s[pos] == L'(' || s[pos] == L'（') {
            ++pos;
            hasOperator = true;
            const double inner = ParseExpr();
            SkipWs();
            if (pos < s.size() && (s[pos] == L')' || s[pos] == L'）')) ++pos;
            else ok = false;
            return inner;
        }
        const size_t start = pos;
        bool dotSeen = false;
        while (pos < s.size() && ((s[pos] >= L'0' && s[pos] <= L'9') || (s[pos] == L'.' && !dotSeen))) {
            if (s[pos] == L'.') dotSeen = true;
            ++pos;
        }
        if (pos == start) {
            ok = false;
            return 0.0;
        }
        return _wtof(s.substr(start, pos - start).c_str());
    }
};

void CopyTextToClipboard(HWND owner, const std::wstring& text) {
    if (!OpenClipboard(owner)) return;
    EmptyClipboard();
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    if (HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        if (void* ptr = GlobalLock(hMem)) {
            std::memcpy(ptr, text.c_str(), bytes);
            GlobalUnlock(hMem);
            SetClipboardData(CF_UNICODETEXT, hMem);
        } else {
            GlobalFree(hMem);
        }
    }
    CloseClipboard();
}

void PopLastUtf16CodePoint(std::wstring& s) {
    if (s.empty()) return;
    if (s.size() >= 2 && s.back() >= 0xDC00 && s.back() <= 0xDFFF) {
        const wchar_t prev = s[s.size() - 2];
        if (prev >= 0xD800 && prev <= 0xDBFF) {
            s.pop_back();
        }
    }
    s.pop_back();
}

}  // namespace

bool SpotlightWindow::TryEvaluateMath(const std::wstring& expr, double& outValue) {
    outValue = 0.0;
    if (expr.size() < 2) return false;
    MathParser p{expr};
    const double val = p.ParseExpr();
    p.SkipWs();
    if (!p.ok || !p.hasOperator || p.pos != expr.size() || !std::isfinite(val)) return false;
    outValue = val;
    return true;
}

SpotlightWindow::~SpotlightWindow() {
    if (m_hwnd) DestroyWindow(m_hwnd);
}

void SpotlightWindow::Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx,
                                 Callbacks callbacks) {
    m_host = &host;
    m_gfx = &gfx;
    m_callbacks = std::move(callbacks);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = &SpotlightWindow::WndProc;
    wc.lpszClassName = kSpotlightClass;
    RegisterClassExW(&wc);

    m_hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kSpotlightClass,
                             L"MacDockSpotlight", WS_POPUP, 0, 0, 620, 120, nullptr, nullptr, hInst, this);
    if (!m_hwnd) return;

    const BOOL enableBackdrop = TRUE;
    DwmSetWindowAttribute(m_hwnd, DWMWA_USE_HOSTBACKDROPBRUSH, &enableBackdrop, sizeof(enableBackdrop));
    m_glass.Attach(m_hwnd, host, gfx, true);
}

void SpotlightWindow::EnsureAppsIndexed(const std::vector<DockItemConfig>& pinned) {
    if (m_indexed) return;
    m_indexed = true;
    m_appIndex.clear();

    std::unordered_set<std::wstring> seen;
    for (const auto& p : pinned) {
        if (seen.insert(AppResolver::NormalizeLower(p.name)).second) {
            m_appIndex.push_back(p);
        }
    }

    for (REFKNOWNFOLDERID fid : {FOLDERID_CommonPrograms, FOLDERID_Programs}) {
        const std::wstring dir = Str::KnownFolder(fid);
        if (dir.empty()) continue;
        std::error_code ec;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(
                 std::filesystem::path(dir), std::filesystem::directory_options::skip_permission_denied, ec)) {
            if (ec) break;
            if (!entry.is_regular_file(ec)) continue;
            if (AppResolver::NormalizeLower(entry.path().extension().wstring()) != L".lnk") continue;
            const std::wstring name = entry.path().stem().wstring();
            const std::wstring lower = AppResolver::NormalizeLower(name);
            if (lower.find(L"uninstall") != std::wstring::npos || lower.find(L"卸载") != std::wstring::npos)
                continue;
            if (seen.insert(lower).second) {
                m_appIndex.push_back({name, entry.path().wstring(), L"", L""});
            }
            if (m_appIndex.size() >= 320) break;
        }
    }
}

void SpotlightWindow::Toggle(const std::vector<DockItemConfig>& pinned, HMONITOR monitor, float dpiScale,
                             const Theme& theme, bool useMacIcons) {
    if (m_visible) {
        Hide();
        return;
    }
    if (!m_hwnd) return;

    m_monitor = monitor ? monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    m_dpiScale = std::max(1.0f, dpiScale);
    m_theme = theme;
    m_useMacIcons = useMacIcons;
    m_query.clear();
    m_selectedIndex = 0;

    EnsureAppsIndexed(pinned);
    RebuildResults();
    ReconfigureCardHeight();
    Redraw();

    SetForegroundWindow(m_hwnd);
    SetFocus(m_hwnd);
    m_visible = true;
}

void SpotlightWindow::Hide() {
    if (!m_visible) return;
    m_visible = false;
    ShowWindow(m_hwnd, SW_HIDE);
    m_glass.ReleaseSurfaces();
}

void SpotlightWindow::RebuildResults() {
    m_results.clear();
    const std::wstring q = AppResolver::NormalizeLower(m_query);

    // 1. 数学表达式实时计算结果
    double mathVal = 0.0;
    if (!m_query.empty() && TryEvaluateMath(m_query, mathVal)) {
        wchar_t valBuf[64]{};
        if (std::fabs(mathVal - std::round(mathVal)) < 1e-9) {
            swprintf_s(valBuf, L"%.0f", mathVal);
        } else {
            swprintf_s(valBuf, L"%.6g", mathVal);
        }
        ResultItem r;
        r.kind = 1;
        r.title = std::wstring(L"= ") + valBuf;
        r.subtitle = L"实时计算结果 · 按 Enter 复制到剪贴板";
        r.payload = valBuf;
        m_results.push_back(std::move(r));
    }

    // 2. 内置快捷桌面命令
    struct SysCmd {
        int id;
        const wchar_t* title;
        const wchar_t* keywords;
        const wchar_t* sub;
    };
    static const SysCmd kCmds[] = {
        {1, L"隐藏 / 显示桌面图标", L"桌面图标 desktop icons clean 纯净", L"一键切换纯净无图标 macOS 桌面"},
        {2, L"开启 / 关闭台前调度 (Stage Manager)", L"台前调度 stage manager 窗口", L"左侧 3D 透视实时窗口舞台切换"},
        {3, L"切换深色 / 浅色外观", L"深色 浅色 dark light theme 夜间", L"同步切换系统与 MacDock 液态玻璃主题"},
        {4, L"切换夜览护眼模式 (Night Shift)", L"夜览 护眼 色温 night shift", L"调节屏幕暖色温降低蓝光"},
        {5, L"打开全部应用启动台 (Launchpad)", L"启动台 launchpad 应用", L"全屏查看、搜索与管理所有应用"},
        {6, L"打开 MacDock 偏好设置", L"设置 偏好 preferences macdock", L"自定义 Dock 主题、灵动岛、音乐软件与小组件"},
        {7, L"立即锁定屏幕", L"锁屏 lock screen", L"锁定当前 Windows 工作站"},
        {8, L"清空废纸篓 (回收站)", L"清空回收站 废纸篓 trash recycle", L"安全清理系统回收站文件"},
    };

    for (const auto& c : kCmds) {
        if (q.empty()) {
            if (m_results.size() < 4) {
                m_results.push_back({2, c.title, c.sub, L"", c.id, {}});
            }
        } else if (AppResolver::NormalizeLower(c.title).find(q) != std::wstring::npos ||
                   AppResolver::NormalizeLower(c.keywords).find(q) != std::wstring::npos) {
            m_results.push_back({2, c.title, c.sub, L"", c.id, {}});
        }
        if (m_results.size() >= 6) break;
    }

    // 3. 应用检索匹配
    if (!q.empty()) {
        const int icoPx = std::clamp(static_cast<int>(std::lround(36.0f * m_dpiScale)), 36, 96);
        for (const auto& app : m_appIndex) {
            if (m_results.size() >= 6) break;
            const std::wstring nl = AppResolver::NormalizeLower(app.name);
            const std::wstring tl = AppResolver::NormalizeLower(app.target);
            if (nl.find(q) != std::wstring::npos || tl.find(q) != std::wstring::npos) {
                ResultItem r;
                r.kind = 0;
                r.title = app.name;
                r.subtitle = L"应用程序 · 按 Enter 立即打开";
                r.payload = app.target;
                if (m_useMacIcons) {
                    r.icon = MacAppIcons::TryRenderForTarget(app.target, app.name, icoPx);
                }
                if (r.icon.Empty()) {
                    r.icon = IconExtractor::Extract(app.target, icoPx);
                }
                m_results.push_back(std::move(r));
            }
        }

        // 4. 网页搜索兜底项
        if (m_results.size() < 6) {
            ResultItem web;
            web.kind = 3;
            web.title = L"在浏览器中搜索「" + m_query + L"」";
            web.subtitle = L"网页搜索 · 使用默认浏览器打开";
            web.payload = m_query;
            m_results.push_back(std::move(web));
        }
    }

    m_selectedIndex = std::clamp(m_selectedIndex, 0, std::max(0, static_cast<int>(m_results.size()) - 1));
}

void SpotlightWindow::ReconfigureCardHeight() {
    const float hDip = 58.0f + (m_results.empty() ? 0.0f : (8.0f + m_results.size() * 48.0f));
    m_glass.ConfigureCard(kSpotW, hDip, kShadowPad, 18.0f, m_dpiScale, m_theme, 28.0f,
                          m_theme.dark ? 0.64f : 0.78f);
    m_inputFmt = m_glass.CreateTextFormat(17.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_titleFmt = m_glass.CreateTextFormat(13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_subFmt = m_glass.CreateTextFormat(11.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_badgeFmt = m_glass.CreateTextFormat(10.5f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_TRAILING, false);

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(m_monitor, &mi);
    const int winW = m_glass.WindowWidthPx();
    const int winH = m_glass.WindowHeightPx();
    const int left = mi.rcMonitor.left + ((mi.rcMonitor.right - mi.rcMonitor.left) - winW) / 2;
    const int top = mi.rcMonitor.top + static_cast<int>((mi.rcMonitor.bottom - mi.rcMonitor.top) * 0.21f);
    SetWindowPos(m_hwnd, HWND_TOPMOST, left, top, winW, winH, SWP_SHOWWINDOW);
}

void SpotlightWindow::Redraw() {
    const float s = m_dpiScale;
    const float wPx = m_glass.CardWidthPx();
    const float hPx = m_glass.CardHeightPx();
    const float rPx = std::round(18.0f * s);
    const float line = std::max(1.0f, std::round(1.0f * s));

    m_glass.DrawForeground([&](ID2D1DeviceContext* ctx) {
        ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

        winrt::com_ptr<ID2D1SolidColorBrush> outerB, innerB, textB, subB, sepB, selB, whiteB, badgeB;
        ctx->CreateSolidColorBrush(m_theme.outerBorder.ToD2D(), outerB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, m_theme.dark ? 0.34f : 0.65f), innerB.put());
        ctx->CreateSolidColorBrush(m_theme.tooltipText.ToD2D(), textB.put());
        D2D1_COLOR_F sc = m_theme.tooltipText.ToD2D();
        sc.a *= 0.56f;
        ctx->CreateSolidColorBrush(sc, subB.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.12f) : D2D1::ColorF(0, 0, 0, 0.09f), sepB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.92f), selB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.98f), whiteB.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.14f) : D2D1::ColorF(0, 0, 0, 0.08f), badgeB.put());

        const float o = line * 0.5f;
        ctx->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(o, o, wPx - o, hPx - o), rPx - o, rPx - o),
                                  outerB.get(), line);
        const float inn = line * 1.5f;
        ctx->DrawRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(inn, inn, wPx - inn, hPx - inn), rPx - inn, rPx - inn),
            innerB.get(), line);

        // 搜索放大镜与输入文本
        MacIcons::DrawSearch(ctx, 28.0f * s, 29.0f * s, 20.0f * s, subB.get());
        if (m_inputFmt) {
            const std::wstring shown =
                m_query.empty() ? L"聚焦搜索应用、输入算式 (如 128*45) 或系统指令…" : (m_query + L"|");
            ctx->DrawTextW(shown.c_str(), static_cast<UINT32>(shown.size()), m_inputFmt.get(),
                           D2D1::RectF(50.0f * s, 8.0f * s, (kSpotW - 68.0f) * s, 50.0f * s),
                           m_query.empty() ? subB.get() : textB.get());
        }
        if (m_badgeFmt) {
            ctx->DrawTextW(L"ESC", 3, m_badgeFmt.get(),
                           D2D1::RectF((kSpotW - 64.0f) * s, 18.0f * s, (kSpotW - 18.0f) * s, 40.0f * s),
                           subB.get());
        }

        if (m_results.empty()) return;

        ctx->DrawLine(D2D1::Point2F(14.0f * s, 57.0f * s), D2D1::Point2F((kSpotW - 14.0f) * s, 57.0f * s),
                      sepB.get(), line);

        const auto bmpProps = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));

        for (size_t i = 0; i < m_results.size(); ++i) {
            const auto& r = m_results[i];
            const bool sel = (static_cast<int>(i) == m_selectedIndex);
            const float ry = (62.0f + i * 48.0f) * s;
            const D2D1_RECT_F rowRc = D2D1::RectF(10.0f * s, ry, (kSpotW - 10.0f) * s, ry + 44.0f * s);
            if (sel) {
                ctx->FillRoundedRectangle(D2D1::RoundedRect(rowRc, 10.0f * s, 10.0f * s), selB.get());
            }

            const float icoX = 20.0f * s;
            const float icoY = ry + 6.0f * s;
            const float icoSz = 32.0f * s;
            if (!r.icon.Empty()) {
                winrt::com_ptr<ID2D1Bitmap1> bmp;
                if (SUCCEEDED(ctx->CreateBitmap(
                        D2D1::SizeU(static_cast<UINT32>(r.icon.width), static_cast<UINT32>(r.icon.height)),
                        r.icon.bgra.data(), static_cast<UINT32>(r.icon.width) * 4, bmpProps, bmp.put())) &&
                    bmp) {
                    const D2D1_RECT_F dst = D2D1::RectF(icoX, icoY, icoX + icoSz, icoY + icoSz);
                    ctx->DrawBitmap(bmp.get(), &dst, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                }
            } else {
                ctx->FillRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(icoX, icoY, icoX + icoSz, icoY + icoSz), 8.0f * s,
                                      8.0f * s),
                    sel ? whiteB.get() : badgeB.get());
                MacIcons::DrawSearch(ctx, icoX + icoSz * 0.5f, icoY + icoSz * 0.5f, 15.0f * s,
                                     sel ? selB.get() : textB.get());
            }

            if (m_titleFmt) {
                ctx->DrawTextW(r.title.c_str(), static_cast<UINT32>(r.title.size()), m_titleFmt.get(),
                               D2D1::RectF(62.0f * s, ry + 4.0f * s, (kSpotW - 76.0f) * s, ry + 24.0f * s),
                               sel ? whiteB.get() : textB.get());
            }
            if (m_subFmt) {
                ctx->DrawTextW(r.subtitle.c_str(), static_cast<UINT32>(r.subtitle.size()), m_subFmt.get(),
                               D2D1::RectF(62.0f * s, ry + 23.0f * s, (kSpotW - 76.0f) * s, ry + 41.0f * s),
                               sel ? whiteB.get() : subB.get());
            }
            if (sel && m_badgeFmt) {
                ctx->DrawTextW(L"↵ 打开", 4, m_badgeFmt.get(),
                               D2D1::RectF((kSpotW - 74.0f) * s, ry, (kSpotW - 20.0f) * s, ry + 44.0f * s),
                               whiteB.get());
            }
        }
    });
}

void SpotlightWindow::ExecuteSelected(int index) {
    if (index < 0 || static_cast<size_t>(index) >= m_results.size()) return;
    const ResultItem item = m_results[index];
    Hide();

    if (item.kind == 0) {
        Launcher::LaunchAsync(item.payload);
    } else if (item.kind == 1) {
        CopyTextToClipboard(m_hwnd, item.payload);
    } else if (item.kind == 2) {
        switch (item.cmdId) {
            case 1:
                if (m_callbacks.onToggleDesktopIcons) m_callbacks.onToggleDesktopIcons();
                else SystemControl::ToggleDesktopIcons();
                break;
            case 2:
                if (m_callbacks.onToggleStageManager) m_callbacks.onToggleStageManager();
                break;
            case 3:
                if (m_callbacks.onToggleDarkTheme) m_callbacks.onToggleDarkTheme();
                break;
            case 4:
                SystemControl::SetNightShiftEnabled(!SystemControl::IsNightShiftEnabled());
                break;
            case 5:
                if (m_callbacks.onOpenLaunchpad) m_callbacks.onOpenLaunchpad();
                break;
            case 6:
                if (m_callbacks.onOpenPreferences) m_callbacks.onOpenPreferences();
                break;
            case 7:
                SystemAudio::LockScreen();
                break;
            case 8:
                Launcher::EmptyRecycleBin(nullptr);
                break;
        }
    } else if (item.kind == 3) {
        Launcher::LaunchAsync(L"https://www.bing.com/search?q=" + item.payload);
    }
}

LRESULT CALLBACK SpotlightWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    SpotlightWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<SpotlightWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<SpotlightWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleMessage(hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT SpotlightWindow::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE) Hide();
            return 0;

        case WM_IME_STARTCOMPOSITION: {
            if (HIMC himc = ImmGetContext(hwnd)) {
                COMPOSITIONFORM cf{};
                cf.dwStyle = CFS_POINT;
                cf.ptCurrentPos = {static_cast<LONG>((kShadowPad + 54.0f) * m_dpiScale),
                                   static_cast<LONG>((kShadowPad + 44.0f) * m_dpiScale)};
                ImmSetCompositionWindow(himc, &cf);
                ImmReleaseContext(hwnd, himc);
            }
            break;
        }

        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) {
                if (!m_query.empty()) {
                    m_query.clear();
                    m_selectedIndex = 0;
                    RebuildResults();
                    ReconfigureCardHeight();
                    Redraw();
                } else {
                    Hide();
                }
                return 0;
            }
            if (wParam == VK_DOWN && !m_results.empty()) {
                m_selectedIndex = (m_selectedIndex + 1) % static_cast<int>(m_results.size());
                Redraw();
                return 0;
            }
            if (wParam == VK_UP && !m_results.empty()) {
                m_selectedIndex =
                    (m_selectedIndex - 1 + static_cast<int>(m_results.size())) % static_cast<int>(m_results.size());
                Redraw();
                return 0;
            }
            if (wParam == VK_RETURN) {
                ExecuteSelected(m_selectedIndex);
                return 0;
            }
            if (wParam == VK_BACK && !m_query.empty()) {
                PopLastUtf16CodePoint(m_query);
                m_selectedIndex = 0;
                RebuildResults();
                ReconfigureCardHeight();
                Redraw();
                return 0;
            }
            break;

        case WM_CHAR: {
            const wchar_t ch = static_cast<wchar_t>(wParam);
            if (ch >= 32 && ch != 127 && m_query.size() < 64) {
                m_query.push_back(ch);
                m_selectedIndex = 0;
                RebuildResults();
                ReconfigureCardHeight();
                Redraw();
            }
            return 0;
        }

        case WM_MOUSEMOVE: {
            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            if (ly >= 62.0f) {
                const int idx = static_cast<int>((ly - 62.0f) / 48.0f);
                if (idx >= 0 && static_cast<size_t>(idx) < m_results.size() && idx != m_selectedIndex) {
                    m_selectedIndex = idx;
                    Redraw();
                }
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            const float padDip = m_glass.ShadowPadPx() / m_dpiScale;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            if (ly >= 62.0f) {
                const int idx = static_cast<int>((ly - 62.0f) / 48.0f);
                if (idx >= 0 && static_cast<size_t>(idx) < m_results.size()) {
                    ExecuteSelected(idx);
                }
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
