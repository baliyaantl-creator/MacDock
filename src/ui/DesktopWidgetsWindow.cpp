#include "pch.h"

#include "core/MathUtil.h"
#include "core/StringUtil.h"
#include "render/CompositionHost.h"
#include "render/GraphicsDevice.h"
#include "render/LiquidGlass.h"
#include "shell/AppResolver.h"
#include "shell/Launcher.h"
#include "ui/ContextMenuWindow.h"
#include "ui/DesktopWidgetsWindow.h"
#include "ui/LaunchpadWidgetLogic.h"
#include "ui/MacIcons.h"

#ifndef DWMWA_USE_HOSTBACKDROPBRUSH
#define DWMWA_USE_HOSTBACKDROPBRUSH 17
#endif

namespace {

constexpr wchar_t kWidgetsClass[] = L"MacDockDesktopWidgetItem";
constexpr float kShadowPad = 12.0f;
constexpr UINT_PTR kTimerWidgetTick = 301;
constexpr UINT_PTR kTimerNoteCaret = 302;
constexpr UINT_PTR kTimerLaunchAnim = 303;
constexpr UINT kLaunchpadIconsMsg = WM_APP + 40;

struct LaunchpadIconResult {
    std::vector<std::pair<std::wstring, IconBitmap>> icons;
};

// 桌面启动台布局
constexpr int kLaunchCols = 4;
constexpr int kLaunchRows = 4;
constexpr float kLaunchPad = 14.0f;
constexpr float kLaunchGap = 8.0f;
constexpr float kLaunchHeaderH = 46.0f;
constexpr int kLaunchIconPx = 64;
constexpr size_t kLaunchMaxItems = 64;

void WidgetDimensions(const std::wstring& type, float& outW, float& outH) {
    if (type == L"clock") {
        outW = 246.0f;
        outH = 128.0f;
    } else if (type == L"weather") {
        outW = 246.0f;
        outH = 148.0f;
    } else if (type == L"calendar") {
        outW = 246.0f;
        outH = 224.0f;
    } else if (type == L"sysmon") {
        outW = 246.0f;
        outH = 132.0f;
    } else if (type == L"battery") {
        outW = 246.0f;
        outH = 138.0f;
    } else if (type == L"music") {
        outW = 246.0f;
        outH = 148.0f;
    } else if (type == L"pomodoro") {
        outW = 246.0f;
        outH = 142.0f;
    } else if (type == L"launchpad") {
        // 4×4 桌面快捷方式/文件夹网格
        outW = LaunchpadWidgetLogic::kWidthDip;
        outH = LaunchpadWidgetLogic::kExpandedHeightDip;
    } else {
        // note 快捷便签
        outW = 246.0f;
        outH = 172.0f;
    }
}

void PopLastUtf16(std::wstring& s) {
    if (s.empty()) return;
    if (s.size() >= 2 && s.back() >= 0xDC00 && s.back() <= 0xDFFF) {
        const wchar_t prev = s[s.size() - 2];
        if (prev >= 0xD800 && prev <= 0xDBFF) s.pop_back();
    }
    s.pop_back();
}

int DaysInMonth(int y, int m) {
    static const int kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int d = kDays[std::clamp(m - 1, 0, 11)];
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || (y % 400 == 0))) d = 29;
    return d;
}

int FirstWeekdayOfMonth(int y, int m) {
    static const int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (m < 3) y -= 1;
    return (y + y / 4 - y / 100 + y / 400 + t[m - 1] + 1) % 7;
}

void DrawChevron(ID2D1DeviceContext* ctx, float cx, float cy, float halfW, float halfH, bool up,
                 float stroke, ID2D1Brush* brush) {
    if (!ctx || !brush) return;
    winrt::com_ptr<ID2D1Factory> factory;
    ctx->GetFactory(factory.put());
    winrt::com_ptr<ID2D1StrokeStyle> style;
    if (factory) {
        const D2D1_STROKE_STYLE_PROPERTIES props = D2D1::StrokeStyleProperties(
            D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
        factory->CreateStrokeStyle(&props, nullptr, 0, style.put());
    }
    const float yTip = up ? (cy - halfH) : (cy + halfH);
    const float yEdge = up ? (cy + halfH) : (cy - halfH);
    ctx->DrawLine(D2D1::Point2F(cx - halfW, yEdge), D2D1::Point2F(cx, yTip), brush, stroke, style.get());
    ctx->DrawLine(D2D1::Point2F(cx, yTip), D2D1::Point2F(cx + halfW, yEdge), brush, stroke, style.get());
}

void DrawProgressRing(ID2D1DeviceContext* ctx, float cx, float cy, float rad, float stroke, float ratio,
                      ID2D1Brush* trackB, ID2D1Brush* fillB) {
    ctx->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad, rad), trackB, stroke);
    const int segs = 40;
    const int active = static_cast<int>(std::lround(segs * mathx::Clamp(ratio, 0.0f, 1.0f)));
    for (int i = 0; i < active; ++i) {
        const float a0 = -mathx::kPi * 0.5f + (2.0f * mathx::kPi * i) / segs;
        const float a1 = -mathx::kPi * 0.5f + (2.0f * mathx::kPi * (i + 1)) / segs;
        ctx->DrawLine(D2D1::Point2F(cx + std::cos(a0) * rad, cy + std::sin(a0) * rad),
                      D2D1::Point2F(cx + std::cos(a1) * rad, cy + std::sin(a1) * rad), fillB, stroke);
    }
}

void DrawWeatherVectorIcon(ID2D1DeviceContext* ctx, int kind, float cx, float cy, float s,
                           ID2D1SolidColorBrush* sunB, ID2D1SolidColorBrush* cloudB,
                           ID2D1SolidColorBrush* rainB) {
    if (kind == 0) {
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 12.0f * s, 12.0f * s), sunB);
        for (int i = 0; i < 8; ++i) {
            const float a = static_cast<float>(i) * (mathx::kPi * 0.25f);
            ctx->DrawLine(D2D1::Point2F(cx + std::cos(a) * 15.5f * s, cy + std::sin(a) * 15.5f * s),
                          D2D1::Point2F(cx + std::cos(a) * 20.0f * s, cy + std::sin(a) * 20.0f * s), sunB,
                          2.2f * s);
        }
        return;
    }
    if (kind == 1) {
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + 7.0f * s, cy - 8.0f * s), 9.0f * s, 9.0f * s),
                         sunB);
    }
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - 8.0f * s, cy + 2.0f * s), 9.0f * s, 9.0f * s), cloudB);
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + 2.0f * s, cy - 3.0f * s), 11.0f * s, 10.5f * s),
                     cloudB);
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + 12.0f * s, cy + 3.0f * s), 8.0f * s, 8.0f * s),
                     cloudB);
    ctx->FillRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(cx - 15.0f * s, cy + 1.0f * s, cx + 18.0f * s, cy + 11.0f * s),
                          5.0f * s, 5.0f * s),
        cloudB);

    if (kind == 2 || kind == 4) {
        for (int i = -1; i <= 1; ++i) {
            const float rx = cx + i * 8.5f * s;
            ctx->DrawLine(D2D1::Point2F(rx, cy + 14.0f * s), D2D1::Point2F(rx - 2.5f * s, cy + 20.0f * s),
                          rainB, 2.0f * s);
        }
    } else if (kind == 3) {
        for (int i = -1; i <= 1; ++i) {
            ctx->FillEllipse(
                D2D1::Ellipse(D2D1::Point2F(cx + i * 8.5f * s, cy + 17.0f * s), 2.3f * s, 2.3f * s), cloudB);
        }
    }
}

bool IsWidgetWindowClass(HWND hwnd) {
    if (!hwnd) return false;
    wchar_t cls[64]{};
    return GetClassNameW(hwnd, cls, ARRAYSIZE(cls)) > 0 && wcscmp(cls, kWidgetsClass) == 0;
}

// 查找承载 SHELLDLL_DefView（桌面图标层）的顶层宿主窗口：
// Win10/11 + Wallpaper Engine 下通常在某个 WorkerW 内，Win11 24H2 或默认桌面下在 Progman 内。
HWND FindDesktopHostWindow() {
    static HWND s_cachedHost = nullptr;
    if (s_cachedHost && IsWindow(s_cachedHost) &&
        FindWindowExW(s_cachedHost, nullptr, L"SHELLDLL_DefView", nullptr) != nullptr) {
        return s_cachedHost;
    }

    HWND progman = FindWindowW(L"Progman", nullptr);
    if (progman && FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr) != nullptr) {
        s_cachedHost = progman;
        return s_cachedHost;
    }

    HWND workerHost = nullptr;
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            if (FindWindowExW(hwnd, nullptr, L"SHELLDLL_DefView", nullptr) != nullptr) {
                *reinterpret_cast<HWND*>(lp) = hwnd;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&workerHost));

    s_cachedHost = workerHost ? workerHost : progman;
    return s_cachedHost;
}

// 返回能把小组件稳稳置于桌面图标/壁纸层正上方、同时严格低于所有普通应用窗口的 hwndInsertAfter。
HWND ComputeInsertAfterAboveDesktop(HWND desktopHost, HWND selfHwnd) {
    if (!desktopHost || !IsWindow(desktopHost)) return HWND_BOTTOM;
    HWND above = GetWindow(desktopHost, GW_HWNDPREV);
    for (int step = 0; above && step < 256; ++step) {
        if (above != selfHwnd && above != desktopHost && !IsWidgetWindowClass(above)) {
            if ((GetWindowLongPtrW(above, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0) {
                return HWND_TOP;
            }
            return above;
        }
        above = GetWindow(above, GW_HWNDPREV);
    }
    return HWND_TOP;
}

bool IsWindowBelowDesktopHost(HWND desktopHost, HWND hwnd) {
    if (!desktopHost || !hwnd || !IsWindow(desktopHost) || !IsWindow(hwnd)) return false;
    HWND cur = GetWindow(desktopHost, GW_HWNDNEXT);
    for (int step = 0; cur && step < 256; ++step, cur = GetWindow(cur, GW_HWNDNEXT)) {
        if (cur == hwnd) return true;
    }
    return false;
}

}  // namespace

DesktopWidgetsWindow::~DesktopWidgetsWindow() {
    DestroyAllInstances();
}

void DesktopWidgetsWindow::Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx,
                                      WeatherService& weather, MediaSession& media,
                                      ContextMenuWindow& contextMenu, Callbacks callbacks) {
    m_hInst = hInst;
    m_host = &host;
    m_gfx = &gfx;
    m_weather = &weather;
    m_media = &media;
    m_contextMenu = &contextMenu;
    m_callbacks = std::move(callbacks);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = &DesktopWidgetsWindow::WndProc;
    wc.lpszClassName = kWidgetsClass;
    RegisterClassExW(&wc);
}

void DesktopWidgetsWindow::DestroyAllInstances() {
    for (auto& inst : m_instances) {
        if (inst && inst->hwnd) {
            KillTimer(inst->hwnd, kTimerWidgetTick);
            KillTimer(inst->hwnd, kTimerNoteCaret);
            KillTimer(inst->hwnd, kTimerLaunchAnim);
            DestroyWindow(inst->hwnd);
            inst->hwnd = nullptr;
        }
    }
    m_instances.clear();
}

size_t DesktopWidgetsWindow::ActiveWidgetCount() const {
    return m_instances.size();
}

void DesktopWidgetsWindow::BeginEditNote(WidgetInstance& w) {
    if (w.cfg.type != L"note" || !w.hwnd) return;
    w.editingNote = true;
    w.caretVisible = true;
    // 移除 WS_EX_NOACTIVATE 以便获取键盘焦点与中文拼音输入法候选框
    const LONG_PTR ex = GetWindowLongPtrW(w.hwnd, GWL_EXSTYLE);
    SetWindowLongPtrW(w.hwnd, GWL_EXSTYLE, ex & ~WS_EX_NOACTIVATE);
    SetWindowPos(w.hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetForegroundWindow(w.hwnd);
    SetFocus(w.hwnd);
    SetTimer(w.hwnd, kTimerNoteCaret, 500, nullptr);
    RedrawWidget(w);
}

void DesktopWidgetsWindow::EndEditNote(WidgetInstance& w) {
    if (!w.editingNote || !w.hwnd) return;
    w.editingNote = false;
    KillTimer(w.hwnd, kTimerNoteCaret);
    const LONG_PTR ex = GetWindowLongPtrW(w.hwnd, GWL_EXSTYLE);
    SetWindowLongPtrW(w.hwnd, GWL_EXSTYLE, ex | WS_EX_NOACTIVATE);
    const HWND insertAfter = ComputeInsertAfterAboveDesktop(FindDesktopHostWindow(), w.hwnd);
    SetWindowPos(w.hwnd, insertAfter, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    RedrawWidget(w);
}

void DesktopWidgetsWindow::CreateInstance(const WidgetConfig& cfg) {
    if (!m_hInst || !m_host || !m_gfx) return;
    auto inst = std::make_unique<WidgetInstance>();
    inst->owner = this;
    inst->cfg = cfg;
    WidgetDimensions(cfg.type, inst->widthDip, inst->heightDip);
    float cornerRadiusDip = 24.0f;
    if (cfg.type == L"launchpad") {
        inst->launchCollapsed = cfg.collapsed;
        inst->heightDip = inst->launchCollapsed ? LaunchpadWidgetLogic::kCollapsedHeightDip
                                                : LaunchpadWidgetLogic::kExpandedHeightDip;
        inst->launchCurrentH = inst->heightDip;
        cornerRadiusDip = LaunchpadWidgetLogic::CornerRadiusForHeight(inst->heightDip);
    }

    SYSTEMTIME now{};
    GetLocalTime(&now);
    inst->calYear = now.wYear;
    inst->calMonth = now.wMonth;
    inst->calLastDrawnDay = now.wYear * 10000 + now.wMonth * 100 + now.wDay;

    inst->hwnd = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kWidgetsClass,
        (L"MacDockWidget_" + cfg.id).c_str(), WS_POPUP, 40, 56, 280, 180, nullptr, nullptr, m_hInst,
        inst.get());
    if (!inst->hwnd) return;

    const BOOL enableBackdrop = TRUE;
    DwmSetWindowAttribute(inst->hwnd, DWMWA_USE_HOSTBACKDROPBRUSH, &enableBackdrop, sizeof(enableBackdrop));
    inst->glass.Attach(inst->hwnd, *m_host, *m_gfx, true);
    inst->glass.ConfigureCard(inst->widthDip, inst->heightDip, kShadowPad, cornerRadiusDip, m_dpiScale,
                              m_theme, 30.0f, m_theme.dark ? 0.28f : 0.40f);
    if (cfg.type == L"launchpad") {
        ApplyLaunchpadOpacity(*inst);
    }
    inst->bigFmt =
        inst->glass.CreateTextFormat(32.0f, DWRITE_FONT_WEIGHT_LIGHT, DWRITE_TEXT_ALIGNMENT_LEADING, false);
    inst->titleFmt =
        inst->glass.CreateTextFormat(13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    inst->bodyFmt =
        inst->glass.CreateTextFormat(11.8f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, false);
    if (inst->bodyFmt) {
        inst->bodyFmt->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        inst->bodyFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    }
    inst->smallFmt =
        inst->glass.CreateTextFormat(11.0f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    inst->centerFmt =
        inst->glass.CreateTextFormat(11.2f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, false);

    if (cfg.type == L"launchpad") {
        inst->labelFmt =
            inst->glass.CreateTextFormat(10.4f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_CENTER, true);
        if (inst->labelFmt) inst->labelFmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        RefreshLaunchpadItems(*inst);
    }

    RedrawWidget(*inst);

    const int padPx = static_cast<int>(inst->glass.ShadowPadPx());
    const int x = m_monLeftPx + static_cast<int>(std::lround(cfg.x * m_dpiScale)) - padPx;
    const int y = m_monTopPx + static_cast<int>(std::lround(cfg.y * m_dpiScale)) - padPx;
    const HWND insertAfter = ComputeInsertAfterAboveDesktop(FindDesktopHostWindow(), inst->hwnd);
    SetWindowPos(inst->hwnd, insertAfter, x, y, inst->glass.WindowWidthPx(), inst->glass.WindowHeightPx(),
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);

    UINT tickMs = 2400;
    if (cfg.type == L"clock" || cfg.type == L"pomodoro" || cfg.type == L"music") tickMs = 1000;
    else if (cfg.type == L"launchpad") tickMs = 12000;
    SetTimer(inst->hwnd, kTimerWidgetTick, tickMs, nullptr);
    m_instances.push_back(std::move(inst));
}

namespace {

bool IsLaunchpadShortcutFile(const std::wstring& nameLower) {
    static const wchar_t* kExts[] = {L".lnk", L".url", L".appref-ms", L".exe", L".bat", L".cmd", L".msc"};
    for (const wchar_t* ext : kExts) {
        const size_t n = wcslen(ext);
        if (nameLower.size() > n && nameLower.compare(nameLower.size() - n, n, ext) == 0) return true;
    }
    return false;
}

void CollectDesktopLaunchItems(const std::wstring& dir, std::vector<DesktopWidgetsWindow::DesktopLaunchItem>& out,
                               std::unordered_set<std::wstring>& seenNames) {
    if (dir.empty()) return;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!fd.cFileName[0]) continue;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (_wcsicmp(fd.cFileName, L"desktop.ini") == 0) continue;
        if ((fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) != 0) continue;

        const bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        const std::wstring nameLower = AppResolver::NormalizeLower(fd.cFileName);
        if (!isDir && !IsLaunchpadShortcutFile(nameLower)) continue;
        if (!seenNames.insert(nameLower).second) continue;

        DesktopWidgetsWindow::DesktopLaunchItem item;
        item.path = dir + L"\\" + fd.cFileName;
        item.isFolder = isDir;
        item.name = isDir ? fd.cFileName : std::filesystem::path(fd.cFileName).stem().wstring();
        out.push_back(std::move(item));
        if (out.size() >= kLaunchMaxItems) break;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

ULONGLONG QueryDirectoryWriteStamp(const std::wstring& dir) {
    if (dir.empty()) return 0;
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(dir.c_str(), GetFileExInfoStandard, &fad)) return 0;
    return (static_cast<ULONGLONG>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
           fad.ftLastWriteTime.dwLowDateTime;
}

}  // namespace

bool DesktopWidgetsWindow::RefreshLaunchpadItems(WidgetInstance& w, bool force) {
    if (w.cfg.type != L"launchpad") return false;

    if (m_desktopUserDir.empty()) m_desktopUserDir = Str::KnownFolder(FOLDERID_Desktop);
    if (m_desktopPublicDir.empty()) m_desktopPublicDir = Str::KnownFolder(FOLDERID_PublicDesktop);

    // 目录修改时间未变化时直接跳过 FindFirstFileW 遍历与排序，右键手动刷新传 force=true 强制重扫
    const ULONGLONG dirStamp =
        QueryDirectoryWriteStamp(m_desktopUserDir) ^ (QueryDirectoryWriteStamp(m_desktopPublicDir) << 1);
    if (!force && dirStamp != 0 && dirStamp == w.launchDirsStamp && !w.launchSignature.empty()) {
        return false;
    }
    w.launchDirsStamp = dirStamp;

    std::vector<DesktopLaunchItem> fresh;
    std::unordered_set<std::wstring> seen;
    CollectDesktopLaunchItems(m_desktopUserDir, fresh, seen);
    CollectDesktopLaunchItems(m_desktopPublicDir, fresh, seen);
    std::sort(fresh.begin(), fresh.end(), [](const DesktopLaunchItem& a, const DesktopLaunchItem& b) {
        if (a.isFolder != b.isFolder) return a.isFolder;
        return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0;
    });

    std::wstring signature;
    signature.reserve(fresh.size() * 48);
    for (const auto& item : fresh) {
        signature += item.path;
        signature.push_back(L'\x1F');
        signature += item.name;
        signature.push_back(L'\x1F');
        signature.push_back(item.isFolder ? L'D' : L'F');
    }
    if (signature == w.launchSignature) return false;

    std::unordered_map<std::wstring, IconBitmap> newCache;
    newCache.reserve(fresh.size());
    for (auto& item : fresh) {
        const std::wstring key = AppResolver::NormalizeLower(item.path);
        if (auto it = w.launchIconCache.find(key); it != w.launchIconCache.end() && !it->second.Empty()) {
            item.icon = it->second;
            newCache.emplace(key, it->second);
        }
    }

    w.launchItems = std::move(fresh);
    w.launchIconCache = std::move(newCache);
    w.launchSignature = std::move(signature);
    w.launchHover = -1;
    w.launchPressed = -1;
    const int totalRows = static_cast<int>((w.launchItems.size() + kLaunchCols - 1) / kLaunchCols);
    const int maxStart = std::max(0, totalRows - kLaunchRows);
    w.launchScrollRow = std::clamp(w.launchScrollRow, 0, maxStart);
    if (!w.launchCollapsed) RequestLaunchpadIcons(w);
    return true;
}

void DesktopWidgetsWindow::RequestLaunchpadIcons(WidgetInstance& w) {
    if (w.cfg.type != L"launchpad" || w.launchIconsLoading || !w.hwnd) return;

    std::vector<std::wstring> missing;
    for (const auto& item : w.launchItems) {
        if (item.icon.Empty() &&
            w.launchIconFailed.find(AppResolver::NormalizeLower(item.path)) == w.launchIconFailed.end()) {
            missing.push_back(item.path);
        }
    }
    if (missing.empty()) return;

    w.launchIconsLoading = true;
    const HWND hwnd = w.hwnd;
    try {
        std::thread([hwnd, missing]() {
            const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            auto* result = new LaunchpadIconResult();
            result->icons.reserve(missing.size());
            for (const auto& path : missing) {
                result->icons.emplace_back(AppResolver::NormalizeLower(path),
                                           IconExtractor::Extract(path, kLaunchIconPx));
            }
            if (IsWindow(hwnd)) {
                if (!PostMessageW(hwnd, kLaunchpadIconsMsg, 0, reinterpret_cast<LPARAM>(result))) {
                    delete result;
                }
            } else {
                delete result;
            }
            if (SUCCEEDED(hr)) CoUninitialize();
        }).detach();
    } catch (...) {
        w.launchIconsLoading = false;
    }
}

int DesktopWidgetsWindow::HitTestLaunchpadItem(const WidgetInstance& w, float lx, float ly) const {
    for (const auto& [rc, index] : w.launchHitRects) {
        if (rc.Contains(lx, ly)) return static_cast<int>(index);
    }
    return -1;
}

void DesktopWidgetsWindow::Configure(bool enabled, const std::vector<WidgetConfig>& widgets,
                                     const std::wstring& weatherCity, const std::wstring& quickNote,
                                     float launchpadOpacity, HMONITOR monitor, float dpiScale,
                                     const Theme& theme) {
    m_enabled = enabled;
    m_monitor = monitor ? monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    m_dpiScale = std::max(1.0f, dpiScale);
    m_theme = theme;
    m_weatherCity = weatherCity;
    m_quickNote = quickNote;
    m_launchpadOpacity = mathx::Clamp(launchpadOpacity, 0.0f, 1.0f);

    DestroyAllInstances();
    if (!m_enabled) return;

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(m_monitor, &mi);
    m_monLeftPx = mi.rcMonitor.left;
    m_monTopPx = mi.rcMonitor.top;

    m_metrics = m_sampler.SampleMetrics();
    m_battery = SystemAudio::QueryBattery();
    if (m_media) m_mediaSnap = m_media->Snapshot();

    bool hasWeather = false;
    for (const auto& wc : widgets) {
        if (!wc.enabled) continue;
        if (wc.type == L"weather") hasWeather = true;
        CreateInstance(wc);
    }
    if (hasWeather && m_weather) {
        m_weather->RequestRefresh(m_weatherCity, false);
    }
}

void DesktopWidgetsWindow::ApplyTheme(const Theme& theme) {
    m_theme = theme;
    for (auto& inst : m_instances) {
        if (!inst || !inst->hwnd) continue;
        inst->glass.ApplyTheme(theme, theme.dark ? 0.28f : 0.40f);
        RedrawWidget(*inst);
    }
}

void DesktopWidgetsWindow::SyncQuickNote(const std::wstring& quickNote) {
    m_quickNote = quickNote;
    for (auto& inst : m_instances) {
        if (inst && inst->cfg.type == L"note") RedrawWidget(*inst);
    }
}

void DesktopWidgetsWindow::EnsureAboveDesktop() {
    if (!m_enabled || m_instances.empty()) return;
    HWND desktopHost = FindDesktopHostWindow();
    if (!desktopHost) return;
    for (auto& inst : m_instances) {
        if (!inst || !inst->hwnd || !IsWindow(inst->hwnd) || inst->editingNote || inst->dragging) continue;
        // 仅在小组件确实落到桌面宿主窗口（WorkerW/Progman）下方时才抬升，正常情况零 SetWindowPos 零闪烁。
        if (IsWindowBelowDesktopHost(desktopHost, inst->hwnd)) {
            const HWND insertAfter = ComputeInsertAfterAboveDesktop(desktopHost, inst->hwnd);
            SetWindowPos(inst->hwnd, insertAfter, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }
    }
}

void DesktopWidgetsWindow::ApplyLaunchpadOpacity(WidgetInstance& w) {
    if (w.cfg.type != L"launchpad") return;
    w.glass.SetPlateOpacity(LaunchpadWidgetLogic::EffectivePlateOpacity(m_launchpadOpacity, w.launchCollapsed));
}

void DesktopWidgetsWindow::SetLaunchpadOpacity(float opacity) {
    m_launchpadOpacity = mathx::Clamp(opacity, 0.0f, 1.0f);
    for (auto& inst : m_instances) {
        if (!inst || !inst->hwnd || inst->cfg.type != L"launchpad") continue;
        ApplyLaunchpadOpacity(*inst);
        if (!inst->launchAnimActive) RedrawWidget(*inst);
    }
}

void DesktopWidgetsWindow::ToggleLaunchpadCollapsed(WidgetInstance& w) {
    if (w.cfg.type != L"launchpad" || !w.hwnd) return;
    const bool nextCollapsed = !w.launchCollapsed;
    w.launchCollapsed = nextCollapsed;
    w.cfg.collapsed = nextCollapsed;
    w.launchHover = -1;
    w.launchPressed = -1;
    w.launchToggleHover = false;
    if (m_callbacks.onWidgetCollapsed) m_callbacks.onWidgetCollapsed(w.cfg.id, nextCollapsed);

    const float currentH = w.launchAnimActive ? w.launchCurrentH : w.heightDip;
    const float targetH = nextCollapsed ? LaunchpadWidgetLogic::kCollapsedHeightDip
                                        : LaunchpadWidgetLogic::kExpandedHeightDip;

    if (!nextCollapsed && !w.launchAnimActive) {
        // 展开时先一次性分配完整窗口与表面，立刻裁剪到小条高度后再绘制，避免首帧闪全高。
        w.heightDip = LaunchpadWidgetLogic::kExpandedHeightDip;
        w.glass.ConfigureCard(w.widthDip, w.heightDip, kShadowPad,
                              LaunchpadWidgetLogic::kExpandedRadiusDip, m_dpiScale, m_theme, 30.0f,
                              m_theme.dark ? 0.28f : 0.40f);
        ApplyLaunchpadOpacity(w);
        w.glass.SetVisualClipHeight(LaunchpadWidgetLogic::kCollapsedHeightDip,
                                    LaunchpadWidgetLogic::kCollapsedRadiusDip);
        SetWindowPos(w.hwnd, nullptr, 0, 0, w.glass.WindowWidthPx(), w.glass.WindowHeightPx(),
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        w.launchAnimStartH = LaunchpadWidgetLogic::kCollapsedHeightDip;
        w.launchCurrentH = LaunchpadWidgetLogic::kCollapsedHeightDip;
        w.launchAnimTargetH = targetH;
        w.launchAnimStartTick = GetTickCount64();
        w.launchAnimActive = true;
        RedrawWidget(w);
        RequestLaunchpadIcons(w);
    } else {
        // 折叠或动画中途反向：复用现有满高表面做零分配 GPU 裁剪动画，收尾时再收缩 HWND。
        w.launchAnimStartH = currentH;
        w.launchCurrentH = currentH;
        w.launchAnimTargetH = targetH;
        w.launchAnimStartTick = GetTickCount64();
        w.launchAnimActive = true;
        ApplyLaunchpadOpacity(w);
    }
    SetTimer(w.hwnd, kTimerLaunchAnim, 16, nullptr);
}

void DesktopWidgetsWindow::StepLaunchpadAnimation(WidgetInstance& w) {
    if (!w.launchAnimActive || !w.hwnd) return;
    const ULONGLONG elapsed = GetTickCount64() - w.launchAnimStartTick;
    const float t = std::clamp(
        static_cast<float>(elapsed) / static_cast<float>(LaunchpadWidgetLogic::kAnimDurationMs), 0.0f, 1.0f);
    const float curH = LaunchpadWidgetLogic::LerpHeight(w.launchAnimStartH, w.launchAnimTargetH, t);
    w.launchCurrentH = curH;
    w.glass.SetVisualClipHeight(curH, LaunchpadWidgetLogic::CornerRadiusForHeight(curH));

    if (t >= 1.0f) {
        KillTimer(w.hwnd, kTimerLaunchAnim);
        w.launchAnimActive = false;
        w.heightDip = w.launchCollapsed ? LaunchpadWidgetLogic::kCollapsedHeightDip
                                        : LaunchpadWidgetLogic::kExpandedHeightDip;
        w.launchCurrentH = w.heightDip;
        w.glass.ConfigureCard(w.widthDip, w.heightDip, kShadowPad,
                              LaunchpadWidgetLogic::CornerRadiusForHeight(w.heightDip), m_dpiScale, m_theme,
                              30.0f, m_theme.dark ? 0.28f : 0.40f);
        ApplyLaunchpadOpacity(w);
        SetWindowPos(w.hwnd, nullptr, 0, 0, w.glass.WindowWidthPx(), w.glass.WindowHeightPx(),
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        RedrawWidget(w);
        if (!w.launchCollapsed) RequestLaunchpadIcons(w);
    }
}

void DesktopWidgetsWindow::RedrawWidget(WidgetInstance& w) {
    const float s = m_dpiScale;
    const float wPx = w.glass.CardWidthPx();
    const float hPx = w.glass.CardHeightPx();
    const float cornerDip = (w.cfg.type == L"launchpad")
                                ? LaunchpadWidgetLogic::CornerRadiusForHeight(w.heightDip)
                                : 24.0f;
    const float rPx = std::round(cornerDip * s);
    const float shellOpacity = (w.cfg.type == L"launchpad")
                                   ? LaunchpadWidgetLogic::EffectiveShellOpacity(m_launchpadOpacity,
                                                                                 w.launchCollapsed)
                                   : 1.0f;

    SYSTEMTIME now{};
    GetLocalTime(&now);
    static const wchar_t* kDays[] = {L"周日", L"周一", L"周二", L"周三", L"周四", L"周五", L"周六"};

    w.glass.DrawForeground([&](ID2D1DeviceContext* ctx) {
        ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

        winrt::com_ptr<ID2D1SolidColorBrush> outerB, innerB, textB, subB, trackB, blueB, greenB, sunB,
            cloudB, rainB, redB, pinkB, whiteB, warmTint, pillBg;
        ctx->CreateSolidColorBrush(m_theme.outerBorder.ToD2D(), outerB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, m_theme.dark ? 0.28f : 0.56f), innerB.put());
        ctx->CreateSolidColorBrush(m_theme.tooltipText.ToD2D(), textB.put());
        D2D1_COLOR_F sc = m_theme.tooltipText.ToD2D();
        sc.a *= 0.65f;
        ctx->CreateSolidColorBrush(sc, subB.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.14f) : D2D1::ColorF(0, 0, 0, 0.12f), trackB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.95f), blueB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(48 / 255.0f, 209 / 255.0f, 88 / 255.0f, 0.95f), greenB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 0.80f, 0.18f, 0.96f), sunB.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(0.95f, 0.97f, 1.0f, 0.92f)
                         : D2D1::ColorF(0.24f, 0.30f, 0.42f, 0.86f),
            cloudB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(0.32f, 0.72f, 1.0f, 0.95f), rainB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 69 / 255.0f, 58 / 255.0f, 0.95f), redB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(0.98f, 0.28f, 0.46f, 0.96f), pinkB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.98f), whiteB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 0.82f, 0.24f, 0.14f), warmTint.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.14f) : D2D1::ColorF(0, 0, 0, 0.09f), pillBg.put());

        if (w.cfg.type == L"note") {
            ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0, 0, wPx, hPx), rPx, rPx),
                                      warmTint.get());
        }

        // iOS 26 液态玻璃外壳（曲面高光 + 菲涅耳折射光边，无生硬黑线框！）
        LiquidGlass::DrawGlassShell(ctx, D2D1::RectF(0.0f, 0.0f, wPx, hPx), rPx, m_theme.dark, s,
                                    w.editingNote, shellOpacity);

        if (w.cfg.type == L"clock") {
            const float cx = 58.0f * s;
            const float cy = 64.0f * s;
            const float rad = 38.0f * s;
            ctx->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad, rad), trackB.get(), 2.0f * s);
            for (int h = 0; h < 12; ++h) {
                const float a = static_cast<float>(h) * (mathx::kPi / 6.0f) - mathx::kPi * 0.5f;
                const float r0 = (h % 3 == 0 ? 30.0f : 33.0f) * s;
                ctx->DrawLine(D2D1::Point2F(cx + std::cos(a) * r0, cy + std::sin(a) * r0),
                              D2D1::Point2F(cx + std::cos(a) * 36.0f * s, cy + std::sin(a) * 36.0f * s),
                              subB.get(), (h % 3 == 0 ? 2.0f : 1.2f) * s);
            }
            const float hrA =
                (static_cast<float>(now.wHour % 12) + now.wMinute / 60.0f) * (mathx::kPi / 6.0f) -
                mathx::kPi * 0.5f;
            const float minA =
                (static_cast<float>(now.wMinute) + now.wSecond / 60.0f) * (mathx::kPi / 30.0f) -
                mathx::kPi * 0.5f;
            const float secA = static_cast<float>(now.wSecond) * (mathx::kPi / 30.0f) - mathx::kPi * 0.5f;
            ctx->DrawLine(D2D1::Point2F(cx, cy),
                          D2D1::Point2F(cx + std::cos(hrA) * 20.0f * s, cy + std::sin(hrA) * 20.0f * s),
                          textB.get(), 2.8f * s);
            ctx->DrawLine(D2D1::Point2F(cx, cy),
                          D2D1::Point2F(cx + std::cos(minA) * 28.0f * s, cy + std::sin(minA) * 28.0f * s),
                          textB.get(), 2.0f * s);
            ctx->DrawLine(D2D1::Point2F(cx, cy),
                          D2D1::Point2F(cx + std::cos(secA) * 31.0f * s, cy + std::sin(secA) * 31.0f * s),
                          redB.get(), 1.2f * s);
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 3.0f * s, 3.0f * s), redB.get());

            wchar_t timeBuf[16]{}, dateBuf[48]{};
            swprintf_s(timeBuf, L"%02u:%02u", now.wHour, now.wMinute);
            swprintf_s(dateBuf, L"%u月%u日 %s", now.wMonth, now.wDay,
                       kDays[std::clamp<int>(now.wDayOfWeek, 0, 6)]);
            if (w.bigFmt) {
                ctx->DrawTextW(timeBuf, static_cast<UINT32>(wcslen(timeBuf)), w.bigFmt.get(),
                               D2D1::RectF(112.0f * s, 26.0f * s, (w.widthDip - 14.0f) * s, 70.0f * s),
                               textB.get());
            }
            if (w.titleFmt) {
                ctx->DrawTextW(dateBuf, static_cast<UINT32>(wcslen(dateBuf)), w.titleFmt.get(),
                               D2D1::RectF(114.0f * s, 74.0f * s, (w.widthDip - 14.0f) * s, 96.0f * s),
                               subB.get());
            }
        } else if (w.cfg.type == L"weather") {
            const WeatherSnapshot ws = m_weather ? m_weather->Snapshot() : WeatherSnapshot{};
            if (w.titleFmt) {
                const std::wstring city = ws.city.empty() ? L"本地天气" : ws.city;
                ctx->DrawTextW(city.c_str(), static_cast<UINT32>(city.size()), w.titleFmt.get(),
                               D2D1::RectF(18.0f * s, 14.0f * s, 165.0f * s, 36.0f * s), textB.get());
            }
            DrawWeatherVectorIcon(ctx, ws.iconKind, (w.widthDip - 44.0f) * s, 44.0f * s, s, sunB.get(),
                                  cloudB.get(), rainB.get());
            if (w.bigFmt) {
                const std::wstring temp = ws.tempC + L"°";
                ctx->DrawTextW(temp.c_str(), static_cast<UINT32>(temp.size()), w.bigFmt.get(),
                               D2D1::RectF(18.0f * s, 38.0f * s, 165.0f * s, 86.0f * s), textB.get());
            }
            if (w.smallFmt) {
                const std::wstring cond = ws.loading ? L"正在获取实时天气…" : ws.condition;
                ctx->DrawTextW(cond.c_str(), static_cast<UINT32>(cond.size()), w.smallFmt.get(),
                               D2D1::RectF(18.0f * s, 90.0f * s, (w.widthDip - 18.0f) * s, 110.0f * s),
                               textB.get());
                const std::wstring meta = L"高/低 " + ws.highLow + L"  ·  湿度 " + ws.humidity;
                ctx->DrawTextW(meta.c_str(), static_cast<UINT32>(meta.size()), w.smallFmt.get(),
                               D2D1::RectF(18.0f * s, 114.0f * s, (w.widthDip - 18.0f) * s, 134.0f * s),
                               subB.get());
            }
        } else if (w.cfg.type == L"calendar") {
            wchar_t ymBuf[32]{};
            swprintf_s(ymBuf, L"%d年 %d月", w.calYear, w.calMonth);
            if (w.titleFmt) {
                ctx->DrawTextW(ymBuf, static_cast<UINT32>(wcslen(ymBuf)), w.titleFmt.get(),
                               D2D1::RectF(18.0f * s, 14.0f * s, 172.0f * s, 36.0f * s), redB.get());
            }
            if (w.centerFmt) {
                ctx->DrawTextW(L"<", 1, w.centerFmt.get(),
                               D2D1::RectF(186.0f * s, 12.0f * s, 208.0f * s, 34.0f * s), textB.get());
                ctx->DrawTextW(L">", 1, w.centerFmt.get(),
                               D2D1::RectF(210.0f * s, 12.0f * s, 232.0f * s, 34.0f * s), textB.get());
            }
            static const wchar_t* kWk[] = {L"日", L"一", L"二", L"三", L"四", L"五", L"六"};
            const float colW = (w.widthDip - 28.0f) / 7.0f;
            for (int c = 0; c < 7; ++c) {
                if (w.centerFmt) {
                    ctx->DrawTextW(kWk[c], 1, w.centerFmt.get(),
                                   D2D1::RectF((14.0f + c * colW) * s, 40.0f * s,
                                               (14.0f + (c + 1) * colW) * s, 58.0f * s),
                                   subB.get());
                }
            }
            const int firstWd = FirstWeekdayOfMonth(w.calYear, w.calMonth);
            const int days = DaysInMonth(w.calYear, w.calMonth);
            for (int d = 1; d <= days; ++d) {
                const int cell = firstWd + (d - 1);
                const int r = cell / 7;
                const int c = cell % 7;
                const float x0 = (14.0f + c * colW) * s;
                const float y0 = (60.0f + r * 24.5f) * s;
                const bool isToday = (w.calYear == now.wYear && w.calMonth == now.wMonth && d == now.wDay);
                if (isToday) {
                    ctx->FillEllipse(
                        D2D1::Ellipse(D2D1::Point2F(x0 + colW * 0.5f * s, y0 + 10.5f * s), 9.5f * s,
                                      9.5f * s),
                        redB.get());
                }
                if (w.centerFmt) {
                    const std::wstring ds = std::to_wstring(d);
                    ctx->DrawTextW(ds.c_str(), static_cast<UINT32>(ds.size()), w.centerFmt.get(),
                                   D2D1::RectF(x0, y0, x0 + colW * s, y0 + 21.0f * s),
                                   isToday ? whiteB.get() : textB.get());
                }
            }
        } else if (w.cfg.type == L"sysmon") {
            if (w.titleFmt) {
                ctx->DrawTextW(L"系统资源监控", 6, w.titleFmt.get(),
                               D2D1::RectF(18.0f * s, 14.0f * s, (w.widthDip - 18.0f) * s, 34.0f * s),
                               textB.get());
            }
            auto drawBar = [&](float yDip, const std::wstring& label, float pct, ID2D1SolidColorBrush* fillB) {
                if (w.smallFmt) {
                    ctx->DrawTextW(label.c_str(), static_cast<UINT32>(label.size()), w.smallFmt.get(),
                                   D2D1::RectF(18.0f * s, yDip * s, (w.widthDip - 18.0f) * s,
                                               (yDip + 16.0f) * s),
                                   textB.get());
                }
                const float bx0 = 18.0f * s;
                const float bx1 = (w.widthDip - 18.0f) * s;
                const float by = (yDip + 19.0f) * s;
                const float bh = 7.0f * s;
                ctx->FillRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(bx0, by, bx1, by + bh), bh * 0.5f, bh * 0.5f),
                    trackB.get());
                const float fw = std::max(bh, (bx1 - bx0) * mathx::Clamp(pct / 100.0f, 0.0f, 1.0f));
                ctx->FillRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(bx0, by, bx0 + fw, by + bh), bh * 0.5f, bh * 0.5f), fillB);
            };
            wchar_t cpuLbl[40]{}, ramLbl[64]{};
            swprintf_s(cpuLbl, L"CPU 处理器   %.0f%%", m_metrics.cpuPercent);
            swprintf_s(ramLbl, L"内存   %.0f%% (%.1f/%.0fGB)", m_metrics.ramPercent, m_metrics.ramUsedGb,
                       m_metrics.ramTotalGb);
            drawBar(44.0f, cpuLbl, m_metrics.cpuPercent, blueB.get());
            drawBar(86.0f, ramLbl, m_metrics.ramPercent, greenB.get());
        } else if (w.cfg.type == L"battery") {
            // 组件 6：macOS 电池圆环与预计充满时间组件
            DrawProgressRing(ctx, 56.0f * s, 69.0f * s, 34.0f * s, 6.5f * s, m_battery.percent / 100.0f,
                             trackB.get(),
                             m_battery.charging ? greenB.get()
                                                : (m_battery.percent <= 20 ? redB.get() : greenB.get()));
            if (w.centerFmt) {
                const std::wstring pct = std::to_wstring(m_battery.percent) + L"%";
                ctx->DrawTextW(pct.c_str(), static_cast<UINT32>(pct.size()), w.centerFmt.get(),
                               D2D1::RectF(22.0f * s, 57.0f * s, 90.0f * s, 81.0f * s), textB.get());
            }
            if (w.titleFmt) {
                const wchar_t* bhdr = m_battery.acConnected ? L"电池 · 正在充电" : L"电池 · 独立供电";
                ctx->DrawTextW(bhdr, static_cast<UINT32>(wcslen(bhdr)), w.titleFmt.get(),
                               D2D1::RectF(104.0f * s, 26.0f * s, (w.widthDip - 14.0f) * s, 48.0f * s),
                               textB.get());
            }
            if (w.smallFmt) {
                const std::wstring sum = SystemAudio::FormatBatteryTimeSummary(m_battery);
                ctx->DrawTextW(sum.c_str(), static_cast<UINT32>(sum.size()), w.smallFmt.get(),
                               D2D1::RectF(104.0f * s, 54.0f * s, (w.widthDip - 12.0f) * s, 76.0f * s),
                               m_battery.charging ? greenB.get() : textB.get());
                wchar_t sub[64]{};
                if (m_battery.powerWatts > 0.1f) {
                    swprintf_s(sub, L"功率 %.1f W · %d mWh", m_battery.powerWatts, m_battery.remainingMwh);
                } else {
                    wcscpy_s(sub, L"右键可管理桌面小组件");
                }
                ctx->DrawTextW(sub, static_cast<UINT32>(wcslen(sub)), w.smallFmt.get(),
                               D2D1::RectF(104.0f * s, 82.0f * s, (w.widthDip - 12.0f) * s, 104.0f * s),
                               subB.get());
            }
        } else if (w.cfg.type == L"music") {
            // 组件 7：桌面黑胶歌词播放小组件
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(46.0f * s, 50.0f * s), 26.0f * s, 26.0f * s),
                             pinkB.get());
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(46.0f * s, 50.0f * s), 7.5f * s, 7.5f * s),
                             whiteB.get());

            const std::wstring title =
                (m_mediaSnap.hasSession && !m_mediaSnap.title.empty()) ? m_mediaSnap.title : L"桌面音乐黑胶";
            const std::wstring lyr =
                !m_mediaSnap.currentLyric.empty()
                    ? (L"♪ " + m_mediaSnap.currentLyric)
                    : (m_mediaSnap.hasSession ? m_mediaSnap.artist : L"点击封面调起网易云或播放器");
            if (w.titleFmt) {
                ctx->DrawTextW(title.c_str(), static_cast<UINT32>(title.size()), w.titleFmt.get(),
                               D2D1::RectF(82.0f * s, 22.0f * s, (w.widthDip - 14.0f) * s, 44.0f * s),
                               textB.get());
            }
            if (w.smallFmt) {
                ctx->DrawTextW(lyr.c_str(), static_cast<UINT32>(lyr.size()), w.smallFmt.get(),
                               D2D1::RectF(82.0f * s, 48.0f * s, (w.widthDip - 14.0f) * s, 74.0f * s),
                               m_mediaSnap.hasSyncedLyrics ? pinkB.get() : subB.get());
            }

            // 底部控制按钮栏
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(18.0f * s, 96.0f * s, (w.widthDip - 18.0f) * s, 132.0f * s),
                                  11.0f * s, 11.0f * s),
                pillBg.get());
            MacIcons::DrawMediaPrev(ctx, 68.0f * s, 114.0f * s, 14.5f * s, textB.get());
            if (m_mediaSnap.playing) {
                MacIcons::DrawMediaPause(ctx, 123.0f * s, 114.0f * s, 16.0f * s, pinkB.get());
            } else {
                MacIcons::DrawMediaPlay(ctx, 123.0f * s, 114.0f * s, 16.0f * s, textB.get());
            }
            MacIcons::DrawMediaNext(ctx, 178.0f * s, 114.0f * s, 14.5f * s, textB.get());
        } else if (w.cfg.type == L"pomodoro") {
            // 组件 8：macOS 专注番茄钟 25 分钟环形倒计时
            const float ratio = static_cast<float>(w.pomoRemainSec) / (25.0f * 60.0f);
            DrawProgressRing(ctx, 56.0f * s, 71.0f * s, 35.0f * s, 6.0f * s, ratio, trackB.get(),
                             w.pomoRunning ? pinkB.get() : blueB.get());
            wchar_t mmss[24]{};
            swprintf_s(mmss, L"%02d:%02d", w.pomoRemainSec / 60, w.pomoRemainSec % 60);
            if (w.centerFmt) {
                ctx->DrawTextW(mmss, static_cast<UINT32>(wcslen(mmss)), w.centerFmt.get(),
                               D2D1::RectF(18.0f * s, 59.0f * s, 94.0f * s, 83.0f * s), textB.get());
            }
            if (w.titleFmt) {
                const wchar_t* ph = w.pomoRunning ? L"专注进行中" : L"macOS 专注番茄钟";
                ctx->DrawTextW(ph, static_cast<UINT32>(wcslen(ph)), w.titleFmt.get(),
                               D2D1::RectF(104.0f * s, 26.0f * s, (w.widthDip - 14.0f) * s, 48.0f * s),
                               textB.get());
            }
            const D2D1_RECT_F startBtn = D2D1::RectF(104.0f * s, 60.0f * s, 174.0f * s, 90.0f * s);
            const D2D1_RECT_F resetBtn = D2D1::RectF(180.0f * s, 60.0f * s, 230.0f * s, 90.0f * s);
            ctx->FillRoundedRectangle(D2D1::RoundedRect(startBtn, 9.0f * s, 9.0f * s),
                                      w.pomoRunning ? pinkB.get() : blueB.get());
            ctx->FillRoundedRectangle(D2D1::RoundedRect(resetBtn, 9.0f * s, 9.0f * s), pillBg.get());
            if (w.centerFmt) {
                const wchar_t* st = w.pomoRunning ? L"暂停" : L"开始";
                ctx->DrawTextW(st, static_cast<UINT32>(wcslen(st)), w.centerFmt.get(), startBtn, whiteB.get());
                ctx->DrawTextW(L"重置", 2, w.centerFmt.get(), resetBtn, textB.get());
            }
            if (w.smallFmt) {
                ctx->DrawTextW(L"25 分钟深度专注周期", 10, w.smallFmt.get(),
                               D2D1::RectF(104.0f * s, 98.0f * s, (w.widthDip - 12.0f) * s, 118.0f * s),
                               subB.get());
            }
        } else if (w.cfg.type == L"launchpad") {
            // 组件 9：桌面启动台（支持顶部抽屉折叠为小条、点击右侧展开、以及偏好设置调节背景透明度）
            const bool drawCollapsed = w.launchCollapsed && !w.launchAnimActive;
            const int totalRows =
                static_cast<int>((w.launchItems.size() + kLaunchCols - 1) / kLaunchCols);
            const int maxStart = std::max(0, totalRows - kLaunchRows);
            const bool hasPages = (!w.launchItems.empty() && maxStart > 0);
            const auto hdr = LaunchpadWidgetLogic::ComputeHeaderLayout(drawCollapsed, hasPages, w.widthDip);

            w.launchToggleRect = RectF{hdr.toggleRect.x, hdr.toggleRect.y, hdr.toggleRect.w, hdr.toggleRect.h};
            w.launchExpandHitMinX = hdr.expandHitMinX;
            w.launchPrevRect = RectF{};
            w.launchNextRect = RectF{};

            if (w.titleFmt) {
                ctx->DrawTextW(L"桌面启动台", 5, w.titleFmt.get(),
                               D2D1::RectF(hdr.titleRect.x * s, hdr.titleRect.y * s,
                                           (hdr.titleRect.x + hdr.titleRect.w) * s,
                                           (hdr.titleRect.y + hdr.titleRect.h) * s),
                               textB.get());
            }
            if (w.smallFmt) {
                wchar_t countText[48]{};
                swprintf_s(countText, L"%zu 项", w.launchItems.size());
                ctx->DrawTextW(countText, static_cast<UINT32>(wcslen(countText)), w.smallFmt.get(),
                               D2D1::RectF(hdr.countRect.x * s, hdr.countRect.y * s,
                                           (hdr.countRect.x + hdr.countRect.w) * s,
                                           (hdr.countRect.y + hdr.countRect.h) * s),
                               subB.get());
            }

            if (drawCollapsed) {
                w.launchHitRects.clear();
                const D2D1_RECT_F expPx =
                    D2D1::RectF(hdr.toggleRect.x * s, hdr.toggleRect.y * s,
                                (hdr.toggleRect.x + hdr.toggleRect.w) * s,
                                (hdr.toggleRect.y + hdr.toggleRect.h) * s);
                LiquidGlass::DrawGlassPill(ctx, expPx, 9.0f * s, w.launchToggleHover, false,
                                           D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.92f),
                                           m_theme.dark, s);
                if (w.smallFmt) {
                    ctx->DrawTextW(L"展开", 2, w.smallFmt.get(),
                                   D2D1::RectF((hdr.toggleRect.x + 12.0f) * s, hdr.toggleRect.y * s,
                                               (hdr.toggleRect.x + hdr.toggleRect.w - 20.0f) * s,
                                               (hdr.toggleRect.y + hdr.toggleRect.h) * s),
                                   w.launchToggleHover ? blueB.get() : textB.get());
                }
                DrawChevron(ctx, (hdr.toggleRect.x + hdr.toggleRect.w - 14.0f) * s,
                            (hdr.toggleRect.y + hdr.toggleRect.h * 0.5f + 0.5f) * s, 4.2f * s, 2.5f * s,
                            false, 1.7f * s, w.launchToggleHover ? blueB.get() : textB.get());
            } else {
                const D2D1_RECT_F togPx =
                    D2D1::RectF(hdr.toggleRect.x * s, hdr.toggleRect.y * s,
                                (hdr.toggleRect.x + hdr.toggleRect.w) * s,
                                (hdr.toggleRect.y + hdr.toggleRect.h) * s);
                LiquidGlass::DrawGlassPill(ctx, togPx, 8.0f * s, w.launchToggleHover, false,
                                           D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.92f),
                                           m_theme.dark, s);
                DrawChevron(ctx, (hdr.toggleRect.x + hdr.toggleRect.w * 0.5f) * s,
                            (hdr.toggleRect.y + hdr.toggleRect.h * 0.5f - 0.5f) * s, 4.5f * s, 2.6f * s,
                            true, 1.7f * s, w.launchToggleHover ? blueB.get() : textB.get());

                w.launchHitRects.clear();
                if (w.launchItems.empty()) {
                    if (w.centerFmt) {
                        ctx->DrawTextW(L"桌面暂无快捷方式或文件夹", 12, w.centerFmt.get(),
                                       D2D1::RectF(kLaunchPad * s, (kLaunchHeaderH + 40.0f) * s,
                                                   (w.widthDip - kLaunchPad) * s, (w.heightDip - 20.0f) * s),
                                       subB.get());
                    }
                } else {
                    w.launchScrollRow = std::clamp(w.launchScrollRow, 0, maxStart);

                    if (hasPages) {
                        w.launchPrevRect =
                            RectF{hdr.prevRect.x, hdr.prevRect.y, hdr.prevRect.w, hdr.prevRect.h};
                        w.launchNextRect =
                            RectF{hdr.nextRect.x, hdr.nextRect.y, hdr.nextRect.w, hdr.nextRect.h};
                        const D2D1_RECT_F prevPx =
                            D2D1::RectF(hdr.prevRect.x * s, hdr.prevRect.y * s,
                                        (hdr.prevRect.x + hdr.prevRect.w) * s,
                                        (hdr.prevRect.y + hdr.prevRect.h) * s);
                        const D2D1_RECT_F nextPx =
                            D2D1::RectF(hdr.nextRect.x * s, hdr.nextRect.y * s,
                                        (hdr.nextRect.x + hdr.nextRect.w) * s,
                                        (hdr.nextRect.y + hdr.nextRect.h) * s);
                        ctx->FillRoundedRectangle(
                            D2D1::RoundedRect(prevPx, 7.0f * s, 7.0f * s), pillBg.get());
                        ctx->FillRoundedRectangle(
                            D2D1::RoundedRect(nextPx, 7.0f * s, 7.0f * s), pillBg.get());
                        if (w.centerFmt) {
                            ctx->DrawTextW(L"▲", 1, w.centerFmt.get(), prevPx,
                                           w.launchScrollRow > 0 ? textB.get() : subB.get());
                            ctx->DrawTextW(L"▼", 1, w.centerFmt.get(), nextPx,
                                           w.launchScrollRow < maxStart ? textB.get() : subB.get());
                        }
                    }

                    const float cellW =
                        (w.widthDip - kLaunchPad * 2.0f - (kLaunchCols - 1) * kLaunchGap) / kLaunchCols;
                    const float cellH =
                        (w.heightDip - kLaunchHeaderH - kLaunchPad - (kLaunchRows - 1) * kLaunchGap) /
                        kLaunchRows;

                    const auto bmpProps = D2D1::BitmapProperties1(
                        D2D1_BITMAP_OPTIONS_NONE,
                        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));

                    for (int r = 0; r < kLaunchRows; ++r) {
                        for (int c = 0; c < kLaunchCols; ++c) {
                            const size_t index =
                                static_cast<size_t>((w.launchScrollRow + r) * kLaunchCols + c);
                            if (index >= w.launchItems.size()) break;

                            const float x = kLaunchPad + c * (cellW + kLaunchGap);
                            const float y = kLaunchHeaderH + r * (cellH + kLaunchGap);
                            const RectF cell{x, y, cellW, cellH};
                            if (static_cast<int>(index) == w.launchHover) {
                                ctx->FillRoundedRectangle(
                                    D2D1::RoundedRect(
                                        D2D1::RectF(x * s, y * s, (x + cellW) * s, (y + cellH) * s),
                                        12.0f * s, 12.0f * s),
                                    pillBg.get());
                            }

                            const auto& item = w.launchItems[index];
                            const float iconSize = std::min(46.0f, cellW - 16.0f);
                            const float iconX = x + (cellW - iconSize) * 0.5f;
                            const float iconY = y + 6.0f;
                            if (!item.icon.Empty()) {
                                winrt::com_ptr<ID2D1Bitmap1> bmp;
                                if (SUCCEEDED(ctx->CreateBitmap(
                                        D2D1::SizeU(static_cast<UINT32>(item.icon.width),
                                                    static_cast<UINT32>(item.icon.height)),
                                        item.icon.bgra.data(), static_cast<UINT32>(item.icon.width) * 4,
                                        bmpProps, bmp.put())) &&
                                    bmp) {
                                    const D2D1_RECT_F dst{iconX * s, iconY * s, (iconX + iconSize) * s,
                                                          (iconY + iconSize) * s};
                                    ctx->DrawBitmap(bmp.get(), &dst, 1.0f,
                                                    D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                                }
                            } else {
                                ctx->FillRoundedRectangle(
                                    D2D1::RoundedRect(
                                        D2D1::RectF(iconX * s, iconY * s, (iconX + iconSize) * s,
                                                    (iconY + iconSize) * s),
                                        10.0f * s, 10.0f * s),
                                    pillBg.get());
                            }

                            if (w.labelFmt && !item.name.empty()) {
                                ctx->DrawTextW(item.name.c_str(), static_cast<UINT32>(item.name.size()),
                                               w.labelFmt.get(),
                                               D2D1::RectF((x + 2.0f) * s, (iconY + iconSize + 3.0f) * s,
                                                           (x + cellW - 2.0f) * s, (y + cellH - 2.0f) * s),
                                               textB.get());
                            }
                            w.launchHitRects.emplace_back(cell, index);
                        }
                    }

                    if (totalRows > kLaunchRows) {
                        const float trackX = (w.widthDip - 6.0f) * s;
                        const float trackY = kLaunchHeaderH * s;
                        const float trackH = (w.heightDip - kLaunchHeaderH - kLaunchPad) * s;
                        ctx->FillRoundedRectangle(
                            D2D1::RoundedRect(D2D1::RectF(trackX, trackY, trackX + 3.0f * s, trackY + trackH),
                                              1.5f * s, 1.5f * s),
                            trackB.get());
                        const float thumbH =
                            trackH * static_cast<float>(kLaunchRows) / static_cast<float>(totalRows);
                        const float thumbY =
                            trackY + (trackH - thumbH) * static_cast<float>(w.launchScrollRow) /
                                         static_cast<float>(std::max(1, totalRows - kLaunchRows));
                        ctx->FillRoundedRectangle(
                            D2D1::RoundedRect(D2D1::RectF(trackX, thumbY, trackX + 3.0f * s, thumbY + thumbH),
                                              1.5f * s, 1.5f * s),
                            blueB.get());
                    }
                }
            }
        } else {
            // 组件 5：修复后的桌面快捷便签（直接点击即可打字、中文输入与粘贴！）
            if (w.titleFmt) {
                const wchar_t* hdr = w.editingNote ? L"正在编辑便签" : L"桌面快捷便签";
                ctx->DrawTextW(hdr, static_cast<UINT32>(wcslen(hdr)), w.titleFmt.get(),
                               D2D1::RectF(16.0f * s, 12.0f * s, 140.0f * s, 34.0f * s), sunB.get());
            }
            if (w.editingNote) {
                // 右上角「清空」与「完成」按钮
                const D2D1_RECT_F clrBtn = D2D1::RectF(140.0f * s, 11.0f * s, 182.0f * s, 33.0f * s);
                const D2D1_RECT_F okBtn = D2D1::RectF(186.0f * s, 11.0f * s, 232.0f * s, 33.0f * s);
                ctx->FillRoundedRectangle(D2D1::RoundedRect(clrBtn, 7.0f * s, 7.0f * s), pillBg.get());
                ctx->FillRoundedRectangle(D2D1::RoundedRect(okBtn, 7.0f * s, 7.0f * s), blueB.get());
                if (w.centerFmt) {
                    ctx->DrawTextW(L"清空", 2, w.centerFmt.get(), clrBtn, textB.get());
                    ctx->DrawTextW(L"完成", 2, w.centerFmt.get(), okBtn, whiteB.get());
                }
            } else {
                const D2D1_RECT_F edBtn = D2D1::RectF(168.0f * s, 11.0f * s, 232.0f * s, 33.0f * s);
                ctx->FillRoundedRectangle(D2D1::RoundedRect(edBtn, 7.0f * s, 7.0f * s), pillBg.get());
                if (w.centerFmt) {
                    ctx->DrawTextW(L"点击编辑", 4, w.centerFmt.get(), edBtn, textB.get());
                }
            }

            if (w.bodyFmt) {
                std::wstring body;
                if (w.editingNote) {
                    body = m_quickNote + (w.caretVisible ? L"|" : L"");
                } else {
                    body = m_quickNote.empty() ? L"轻点此处直接输入便签文字（支持中文输入法、回车换行与 Ctrl+V 粘贴）…"
                                               : m_quickNote;
                }
                ctx->DrawTextW(body.c_str(), static_cast<UINT32>(body.size()), w.bodyFmt.get(),
                               D2D1::RectF(16.0f * s, 40.0f * s, (w.widthDip - 16.0f) * s,
                                           (w.heightDip - 12.0f) * s),
                               (m_quickNote.empty() && !w.editingNote) ? subB.get() : textB.get());
            }
        }
    });
}

LRESULT CALLBACK DesktopWidgetsWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    WidgetInstance* inst = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        inst = static_cast<WidgetInstance*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(inst));
    } else {
        inst = reinterpret_cast<WidgetInstance*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return (inst && inst->owner) ? inst->owner->HandleMessage(hwnd, *inst, msg, wParam, lParam)
                                 : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT DesktopWidgetsWindow::HandleMessage(HWND hwnd, WidgetInstance& w, UINT msg, WPARAM wParam,
                                            LPARAM lParam) {
    if (msg == kLaunchpadIconsMsg) {
        std::unique_ptr<LaunchpadIconResult> result(reinterpret_cast<LaunchpadIconResult*>(lParam));
        w.launchIconsLoading = false;
        if (result && w.cfg.type == L"launchpad") {
            bool changed = false;
            for (auto& [key, bmp] : result->icons) {
                if (bmp.Empty()) {
                    w.launchIconFailed.insert(key);
                    continue;
                }
                w.launchIconFailed.erase(key);
                w.launchIconCache[key] = bmp;
                for (auto& item : w.launchItems) {
                    if (item.icon.Empty() && AppResolver::NormalizeLower(item.path) == key) {
                        item.icon = bmp;
                        changed = true;
                    }
                }
            }
            if (changed) RedrawWidget(w);
            RequestLaunchpadIcons(w);
        }
        return 0;
    }

    switch (msg) {
        case WM_MOUSEACTIVATE:
            return w.editingNote ? MA_ACTIVATE : MA_NOACTIVATE;

        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE && w.editingNote) {
                EndEditNote(w);
            }
            return 0;

        case WM_WINDOWPOSCHANGING: {
            // 仅在实际要求调整 Z 序时约束层级：始终保持在桌面宿主（WorkerW/Progman）正上方、
            // 普通应用窗口下方；绝不使用 HWND_BOTTOM，避免点击桌面/Win+D 后被桌面层盖住消失。
            // 拖动移动使用 SWP_NOZORDER，不会触发重排闪烁。
            auto* wp = reinterpret_cast<WINDOWPOS*>(lParam);
            if (wp && !w.editingNote && (wp->flags & SWP_NOZORDER) == 0) {
                wp->hwndInsertAfter = ComputeInsertAfterAboveDesktop(FindDesktopHostWindow(), hwnd);
            }
            return 0;
        }

        case WM_IME_STARTCOMPOSITION: {
            if (w.editingNote) {
                if (HIMC himc = ImmGetContext(hwnd)) {
                    COMPOSITIONFORM cf{};
                    cf.dwStyle = CFS_POINT;
                    cf.ptCurrentPos = {static_cast<LONG>((kShadowPad + 20.0f) * m_dpiScale),
                                       static_cast<LONG>((kShadowPad + 72.0f) * m_dpiScale)};
                    ImmSetCompositionWindow(himc, &cf);
                    ImmReleaseContext(hwnd, himc);
                }
            }
            break;
        }

        case WM_TIMER:
            if (wParam == kTimerLaunchAnim) {
                StepLaunchpadAnimation(w);
                return 0;
            }
            if (wParam == kTimerNoteCaret && w.editingNote) {
                w.caretVisible = !w.caretVisible;
                RedrawWidget(w);
                return 0;
            }
            if (wParam == kTimerWidgetTick && m_enabled) {
                bool needRedraw = false;
                if (w.cfg.type == L"clock") {
                    needRedraw = true;
                } else if (w.cfg.type == L"sysmon") {
                    m_metrics = m_sampler.SampleMetrics();
                    needRedraw = true;
                } else if (w.cfg.type == L"battery") {
                    m_battery = SystemAudio::QueryBattery();
                    needRedraw = true;
                } else if (w.cfg.type == L"music") {
                    if (m_media) m_mediaSnap = m_media->Snapshot();
                    needRedraw = true;
                } else if (w.cfg.type == L"weather") {
                    if (m_weather) m_weather->RequestRefresh(m_weatherCity, false);
                    needRedraw = true;
                } else if (w.cfg.type == L"pomodoro") {
                    if (w.pomoRunning) {
                        if (w.pomoRemainSec > 0) --w.pomoRemainSec;
                        else w.pomoRunning = false;
                        needRedraw = true;
                    }
                } else if (w.cfg.type == L"calendar") {
                    SYSTEMTIME st{};
                    GetLocalTime(&st);
                    const int dayKey = st.wYear * 10000 + st.wMonth * 100 + st.wDay;
                    if (dayKey != w.calLastDrawnDay) {
                        w.calLastDrawnDay = dayKey;
                        needRedraw = true;
                    }
                } else if (w.cfg.type == L"launchpad") {
                    needRedraw = RefreshLaunchpadItems(w, false) && !w.launchAnimActive;
                }
                if (needRedraw) RedrawWidget(w);
            }
            return 0;

        case WM_KEYDOWN:
            if (w.editingNote) {
                if (wParam == VK_ESCAPE) {
                    EndEditNote(w);
                    return 0;
                }
                if (wParam == VK_BACK && !m_quickNote.empty()) {
                    PopLastUtf16(m_quickNote);
                    w.caretVisible = true;
                    if (m_callbacks.onNoteChanged) m_callbacks.onNoteChanged(m_quickNote);
                    RedrawWidget(w);
                    return 0;
                }
                if (wParam == VK_RETURN && m_quickNote.size() < 500) {
                    m_quickNote.push_back(L'\n');
                    w.caretVisible = true;
                    if (m_callbacks.onNoteChanged) m_callbacks.onNoteChanged(m_quickNote);
                    RedrawWidget(w);
                    return 0;
                }
                if (wParam == 'V' && (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
                    if (OpenClipboard(hwnd)) {
                        if (HANDLE hData = GetClipboardData(CF_UNICODETEXT)) {
                            if (const auto* wtxt = static_cast<const wchar_t*>(GlobalLock(hData))) {
                                for (size_t i = 0; wtxt[i] && m_quickNote.size() < 500; ++i) {
                                    if (wtxt[i] != L'\r' && (wtxt[i] >= 32 || wtxt[i] == L'\n')) {
                                        m_quickNote.push_back(wtxt[i]);
                                    }
                                }
                                GlobalUnlock(hData);
                            }
                        }
                        CloseClipboard();
                        if (m_callbacks.onNoteChanged) m_callbacks.onNoteChanged(m_quickNote);
                        RedrawWidget(w);
                    }
                    return 0;
                }
            }
            break;

        case WM_CHAR:
            if (w.editingNote) {
                const wchar_t ch = static_cast<wchar_t>(wParam);
                if (ch >= 32 && ch != 127 && m_quickNote.size() < 500) {
                    m_quickNote.push_back(ch);
                    w.caretVisible = true;
                    if (m_callbacks.onNoteChanged) m_callbacks.onNoteChanged(m_quickNote);
                    RedrawWidget(w);
                }
                return 0;
            }
            break;

        case WM_RBUTTONUP: {
            if (m_contextMenu) {
                POINT pt{};
                GetCursorPos(&pt);
                const std::wstring wid = w.cfg.id;
                const bool isWeather = (w.cfg.type == L"weather");
                const bool isNote = (w.cfg.type == L"note");
                const bool isLaunchpad = (w.cfg.type == L"launchpad");
                std::vector<ContextMenuItem> menu;
                if (isNote) menu.push_back({4, L"编辑便签内容", true, false, false, false});
                if (isWeather) menu.push_back({1, L"立即刷新实时天气", true, false, false, false});
                if (isLaunchpad) {
                    menu.push_back(
                        {6, w.launchCollapsed ? L"展开桌面启动台" : L"折叠桌面启动台", true, false, false, false});
                    menu.push_back({5, L"刷新桌面快捷方式与文件夹", true, false, false, false});
                }
                menu.push_back({2, L"添加与管理桌面小组件…", true, false, false, false});
                menu.push_back(ContextMenuItem::Separator());
                menu.push_back({3, L"移除此小组件", true, false, true, false});
                WidgetInstance* wPtr = &w;
                m_contextMenu->Show(pt.x, pt.y, menu, m_theme, m_dpiScale, [this, wid, wPtr](int id) {
                    if (id == 4 && wPtr) {
                        BeginEditNote(*wPtr);
                    } else if (id == 6 && wPtr) {
                        ToggleLaunchpadCollapsed(*wPtr);
                    } else if (id == 5 && wPtr) {
                        // 手动刷新时重试此前失败的图标并强制重扫桌面目录。
                        wPtr->launchIconFailed.clear();
                        RefreshLaunchpadItems(*wPtr, true);
                        if (!wPtr->launchAnimActive) RedrawWidget(*wPtr);
                    } else if (id == 1 && m_weather) {
                        m_weather->RequestRefresh(m_weatherCity, true);
                    } else if (id == 2 && m_callbacks.onOpenWidgetManager) {
                        m_callbacks.onOpenWidgetManager();
                    } else if (id == 3 && m_callbacks.onRemoveWidget) {
                        m_callbacks.onRemoveWidget(wid);
                    }
                });
            }
            return 0;
        }

        case WM_LBUTTONDOWN: {
            const float padDip = w.glass.ShadowPadPx() / m_dpiScale;
            const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;

            // 桌面启动台：折叠态点击右侧区域展开，展开态点击右上角按钮折叠；图标松手打开，空白可拖动。
            if (w.cfg.type == L"launchpad") {
                if (w.launchCollapsed) {
                    if (lx >= w.launchExpandHitMinX && ly >= 0.0f &&
                        ly <= LaunchpadWidgetLogic::kCollapsedHeightDip) {
                        ToggleLaunchpadCollapsed(w);
                        return 0;
                    }
                } else {
                    const RectF togHit{w.launchToggleRect.x - 4.0f, w.launchToggleRect.y - 4.0f,
                                       w.launchToggleRect.w + 8.0f, w.launchToggleRect.h + 8.0f};
                    if (togHit.Contains(lx, ly)) {
                        ToggleLaunchpadCollapsed(w);
                        return 0;
                    }
                    if (!w.launchAnimActive) {
                        const int totalRows =
                            static_cast<int>((w.launchItems.size() + kLaunchCols - 1) / kLaunchCols);
                        const int maxStart = std::max(0, totalRows - kLaunchRows);
                        if (maxStart > 0) {
                            if (w.launchPrevRect.Contains(lx, ly)) {
                                if (w.launchScrollRow > 0) {
                                    --w.launchScrollRow;
                                    w.launchHover = -1;
                                    RedrawWidget(w);
                                }
                                return 0;
                            }
                            if (w.launchNextRect.Contains(lx, ly)) {
                                if (w.launchScrollRow < maxStart) {
                                    ++w.launchScrollRow;
                                    w.launchHover = -1;
                                    RedrawWidget(w);
                                }
                                return 0;
                            }
                        }
                        const int index = HitTestLaunchpadItem(w, lx, ly);
                        if (index >= 0) {
                            w.launchPressed = index;
                            SetCapture(hwnd);
                            return 0;
                        }
                    }
                }
            }

            // 1. 日历翻月按钮
            if (w.cfg.type == L"calendar" && ly >= 10.0f && ly <= 36.0f) {
                if (lx >= 184.0f && lx <= 209.0f) {
                    if (--w.calMonth < 1) {
                        w.calMonth = 12;
                        --w.calYear;
                    }
                    RedrawWidget(w);
                    return 0;
                }
                if (lx >= 210.0f && lx <= 236.0f) {
                    if (++w.calMonth > 12) {
                        w.calMonth = 1;
                        ++w.calYear;
                    }
                    RedrawWidget(w);
                    return 0;
                }
            }

            // 2. 番茄钟开始/暂停与重置按钮
            if (w.cfg.type == L"pomodoro" && ly >= 56.0f && ly <= 94.0f) {
                if (lx >= 102.0f && lx <= 176.0f) {
                    w.pomoRunning = !w.pomoRunning;
                    RedrawWidget(w);
                    return 0;
                }
                if (lx >= 178.0f && lx <= 234.0f) {
                    w.pomoRunning = false;
                    w.pomoRemainSec = 25 * 60;
                    RedrawWidget(w);
                    return 0;
                }
            }

            // 3. 音乐小组件切歌/播放/封面点击
            if (w.cfg.type == L"music") {
                if (ly >= 94.0f && ly <= 136.0f && m_media) {
                    if (lx >= 42.0f && lx <= 94.0f) m_media->PrevTrack();
                    else if (lx >= 96.0f && lx <= 150.0f) {
                        m_media->TogglePlayPause();
                        m_mediaSnap.playing = !m_mediaSnap.playing;
                    } else if (lx >= 152.0f && lx <= 206.0f) m_media->NextTrack();
                    m_media->RequestRefresh();
                    RedrawWidget(w);
                    return 0;
                }
            }

            // 4. 快捷便签编辑态下「清空」与「完成」按钮
            if (w.cfg.type == L"note" && w.editingNote && ly >= 8.0f && ly <= 36.0f) {
                if (lx >= 138.0f && lx <= 183.0f) {
                    m_quickNote.clear();
                    if (m_callbacks.onNoteChanged) m_callbacks.onNoteChanged(m_quickNote);
                    RedrawWidget(w);
                    return 0;
                }
                if (lx >= 184.0f && lx <= 236.0f) {
                    EndEditNote(w);
                    return 0;
                }
            }

            w.mouseDown = true;
            w.dragging = false;
            SetCapture(w.hwnd);
            GetCursorPos(&w.pressScreenPt);
            RECT wr{};
            GetWindowRect(w.hwnd, &wr);
            w.dragOffset = {w.pressScreenPt.x - wr.left, w.pressScreenPt.y - wr.top};
            return 0;
        }

        case WM_MOUSEMOVE: {
            if (w.cfg.type == L"launchpad") {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                const float padDip = w.glass.ShadowPadPx() / m_dpiScale;
                const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
                const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
                bool toggleHover = false;
                int hover = -1;
                if (w.launchCollapsed) {
                    toggleHover = (lx >= w.launchExpandHitMinX && ly >= 0.0f &&
                                   ly <= LaunchpadWidgetLogic::kCollapsedHeightDip);
                } else if (!w.launchAnimActive) {
                    const RectF togHit{w.launchToggleRect.x - 4.0f, w.launchToggleRect.y - 4.0f,
                                       w.launchToggleRect.w + 8.0f, w.launchToggleRect.h + 8.0f};
                    toggleHover = togHit.Contains(lx, ly);
                    hover = HitTestLaunchpadItem(w, lx, ly);
                }
                if (hover != w.launchHover || toggleHover != w.launchToggleHover) {
                    w.launchHover = hover;
                    w.launchToggleHover = toggleHover;
                    if (!w.launchAnimActive) RedrawWidget(w);
                }
            }
            if (w.mouseDown) {
                POINT pt{};
                GetCursorPos(&pt);
                const int dx = pt.x - w.pressScreenPt.x;
                const int dy = pt.y - w.pressScreenPt.y;
                if (!w.dragging && (dx * dx + dy * dy >= 36)) {
                    w.dragging = true;
                    if (w.editingNote) EndEditNote(w);
                    // 拖动期间暂停 HostBackdrop 实时重采样，彻底消除背景闪烁
                    w.glass.SuspendBackdrop(true);
                }
                if (w.dragging) {
                    SetWindowPos(w.hwnd, nullptr, pt.x - w.dragOffset.x, pt.y - w.dragOffset.y, 0, 0,
                                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                }
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            if (w.cfg.type == L"launchpad" && (w.launchHover != -1 || w.launchToggleHover)) {
                w.launchHover = -1;
                w.launchToggleHover = false;
                if (!w.launchAnimActive) RedrawWidget(w);
            }
            return 0;

        case WM_MOUSEWHEEL:
            if (w.cfg.type == L"launchpad") {
                if (w.launchCollapsed || w.launchAnimActive) return 0;
                const int totalRows =
                    static_cast<int>((w.launchItems.size() + kLaunchCols - 1) / kLaunchCols);
                const int maxStart = std::max(0, totalRows - kLaunchRows);
                if (maxStart > 0) {
                    const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
                    w.launchScrollRow =
                        std::clamp(w.launchScrollRow + (delta > 0 ? -1 : 1), 0, maxStart);
                    w.launchHover = -1;
                    RedrawWidget(w);
                }
                return 0;
            }
            break;

        case WM_CAPTURECHANGED:
            // 拖动中丢失鼠标捕获（Alt+Tab、系统弹窗等）时复位状态并恢复毛玻璃
            if (w.mouseDown || w.dragging) {
                w.mouseDown = false;
                w.dragging = false;
                w.glass.SuspendBackdrop(false);
            }
            return 0;

        case WM_LBUTTONUP:
            if (w.cfg.type == L"launchpad" && w.launchPressed >= 0) {
                const int pressed = w.launchPressed;
                w.launchPressed = -1;
                if (GetCapture() == w.hwnd) ReleaseCapture();

                const float padDip = w.glass.ShadowPadPx() / m_dpiScale;
                const float lx = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
                const float ly = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
                const int hit = HitTestLaunchpadItem(w, lx, ly);
                const DWORD nowTick = GetTickCount();
                const bool doubleClick =
                    pressed == w.launchLastClickIndex && (nowTick - w.launchLastClickTick) < 500;
                if (hit == pressed && pressed >= 0 &&
                    static_cast<size_t>(pressed) < w.launchItems.size() && !doubleClick) {
                    w.launchLastClickTick = nowTick;
                    w.launchLastClickIndex = pressed;
                    Launcher::LaunchAsync(w.launchItems[static_cast<size_t>(pressed)].path);
                }
                return 0;
            }
            if (w.mouseDown) {
                const bool wasDragging = w.dragging;
                w.mouseDown = false;
                w.dragging = false;
                if (GetCapture() == w.hwnd) ReleaseCapture();
                w.glass.SuspendBackdrop(false);

                if (wasDragging) {
                    RECT wr{};
                    GetWindowRect(w.hwnd, &wr);
                    const float padPx = w.glass.ShadowPadPx();
                    const float xDip =
                        std::max(0.0f, static_cast<float>(wr.left - m_monLeftPx + padPx) / m_dpiScale);
                    const float yDip =
                        std::max(0.0f, static_cast<float>(wr.top - m_monTopPx + padPx) / m_dpiScale);
                    w.cfg.x = xDip;
                    w.cfg.y = yDip;
                    if (m_callbacks.onWidgetMoved) m_callbacks.onWidgetMoved(w.cfg.id, xDip, yDip);
                } else if (w.cfg.type == L"note") {
                    // 单击便签小组件任意区域（未拖动）：立即进入实时打字编辑态！
                    BeginEditNote(w);
                } else if (w.cfg.type == L"music" && m_callbacks.onOpenMusicPlayer) {
                    m_callbacks.onOpenMusicPlayer();
                }
            }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
