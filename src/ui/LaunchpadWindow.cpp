#include "pch.h"

#include "core/MathUtil.h"
#include "core/StringUtil.h"
#include "render/CompositionHost.h"
#include "render/GraphicsDevice.h"
#include "shell/AppResolver.h"
#include "shell/Launcher.h"
#include "ui/ContextMenuWindow.h"
#include "ui/LaunchpadWindow.h"
#include "ui/MacAppIcons.h"
#include "ui/MacIcons.h"

#ifndef DWMWA_USE_HOSTBACKDROPBRUSH
#define DWMWA_USE_HOSTBACKDROPBRUSH 17
#endif

namespace {

constexpr wchar_t kLaunchpadClass[] = L"MacDockLaunchpad";
constexpr int kCols = 7;
constexpr int kRows = 5;
constexpr int kPerPage = kCols * kRows;
constexpr UINT_PTR kTimerLpAnim = 901;
constexpr UINT_PTR kTimerLpCaret = 902;
constexpr UINT kMsgIconsUpdated = WM_APP + 71;

constexpr float kSearchBoxWDip = 316.0f;
constexpr float kSearchBoxHDip = 36.0f;
constexpr float kSearchBoxYDip = 36.0f;

bool IsNoiseAppName(const std::wstring& lowerName) {
    return lowerName.find(L"uninstall") != std::wstring::npos ||
           lowerName.find(L"卸载") != std::wstring::npos ||
           lowerName.find(L"readme") != std::wstring::npos ||
           lowerName.find(L"release notes") != std::wstring::npos ||
           lowerName.find(L"帮助文档") != std::wstring::npos;
}

void PopLastCodePoint(std::wstring& s) {
    if (s.empty()) return;
    if (s.size() >= 2 && s.back() >= 0xDC00 && s.back() <= 0xDFFF) {
        const wchar_t prev = s[s.size() - 2];
        if (prev >= 0xD800 && prev <= 0xDBFF) s.pop_back();
    }
    s.pop_back();
}

// 检测提取出的 Win32 图标是否过小或边缘稀疏，若是则在绘制时自动衬托 macOS 磨砂白超椭圆底座
bool NeedsMacSquircleBacking(const IconBitmap& bmp) {
    if (bmp.Empty() || bmp.width < 16 || bmp.height < 16) return true;
    int minX = bmp.width, minY = bmp.height, maxX = 0, maxY = 0;
    size_t visiblePx = 0;
    for (int y = 0; y < bmp.height; ++y) {
        for (int x = 0; x < bmp.width; ++x) {
            const uint8_t a = bmp.bgra[(static_cast<size_t>(y) * bmp.width + x) * 4 + 3];
            if (a > 32) {
                ++visiblePx;
                minX = std::min(minX, x);
                minY = std::min(minY, y);
                maxX = std::max(maxX, x);
                maxY = std::max(maxY, y);
            }
        }
    }
    if (visiblePx == 0) return true;
    const float spanW = static_cast<float>(maxX - minX + 1) / bmp.width;
    const float spanH = static_cast<float>(maxY - minY + 1) / bmp.height;
    return (spanW < 0.66f || spanH < 0.66f);
}

wchar_t GbkCharInitial(wchar_t wc) {
    if (wc >= L'a' && wc <= L'z') return wc;
    if (wc >= L'A' && wc <= L'Z') return static_cast<wchar_t>(wc - L'A' + L'a');
    if (wc >= L'0' && wc <= L'9') return wc;
    if (wc < 0x4E00 || wc > 0x9FA5) return 0;

    // 常见多音/二级汉字快捷纠偏
    if (wc == L'微') return L'w';
    if (wc == L'网') return L'w';
    if (wc == L'易') return L'y';
    if (wc == L'云') return L'y';
    if (wc == L'音') return L'y';
    if (wc == L'乐') return L'y';
    if (wc == L'浏') return L'l';
    if (wc == L'览') return L'l';

    char gbk[4]{};
    BOOL defUsed = FALSE;
    const int len = WideCharToMultiByte(936, 0, &wc, 1, gbk, sizeof(gbk), nullptr, &defUsed);
    if (len != 2 || defUsed) return 0;

    const unsigned char hi = static_cast<unsigned char>(gbk[0]);
    const unsigned char lo = static_cast<unsigned char>(gbk[1]);
    const int code = static_cast<int>(hi) * 256 + static_cast<int>(lo);

    struct Range {
        int lo;
        int hi;
        wchar_t ch;
    };
    static const Range kTable[] = {
        {0xB0A1, 0xB0C4, L'a'}, {0xB0C5, 0xB2C0, L'b'}, {0xB2C1, 0xB4ED, L'c'}, {0xB4EE, 0xB6E9, L'd'},
        {0xB6EA, 0xB7A1, L'e'}, {0xB7A2, 0xB8C0, L'f'}, {0xB8C1, 0xB9FD, L'g'}, {0xB9FE, 0xBBF6, L'h'},
        {0xBBF7, 0xBFA5, L'j'}, {0xBFA6, 0xC0AB, L'k'}, {0xC0AC, 0xC2E7, L'l'}, {0xC2E8, 0xC4C2, L'm'},
        {0xC4C3, 0xC5B5, L'n'}, {0xC5B6, 0xC5BD, L'o'}, {0xC5BE, 0xC6D9, L'p'}, {0xC6DA, 0xC8BA, L'q'},
        {0xC8BB, 0xC8F5, L'r'}, {0xC8F6, 0xCBF9, L's'}, {0xCBFA, 0xCDD9, L't'}, {0xCDDA, 0xCEF3, L'w'},
        {0xCEF4, 0xD1B8, L'x'}, {0xD1B9, 0xD4D0, L'y'}, {0xD4D1, 0xD7F9, L'z'},
    };
    for (const auto& r : kTable) {
        if (code >= r.lo && code <= r.hi) return r.ch;
    }
    return 0;
}

}  // namespace

std::wstring LaunchpadWindow::ExtractPinyinInitials(const std::wstring& text) {
    std::wstring out;
    out.reserve(text.size());
    for (wchar_t c : text) {
        const wchar_t ini = GbkCharInitial(c);
        if (ini != 0) out.push_back(ini);
    }
    return out;
}

LaunchpadWindow::~LaunchpadWindow() {
    m_shuttingDown.store(true);
    if (m_hwnd) {
        KillTimer(m_hwnd, kTimerLpAnim);
        KillTimer(m_hwnd, kTimerLpCaret);
        DestroyWindow(m_hwnd);
    }
    // 等待极短后台图标加载线程安全收尾
    for (int i = 0; i < 30 && m_bgLoading.load(); ++i) {
        Sleep(10);
    }
}

size_t LaunchpadWindow::AppCount() const {
    std::lock_guard<std::mutex> lock(m_iconMutex);
    return m_allApps.size();
}

void LaunchpadWindow::InvalidateGpuIcons() {
    std::lock_guard<std::mutex> lock(m_iconMutex);
    for (auto& a : m_allApps) {
        a.gpuBitmap = nullptr;
    }
}

void LaunchpadWindow::Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx,
                                 ContextMenuWindow& contextMenu, Callbacks callbacks) {
    m_gfx = &gfx;
    m_contextMenu = &contextMenu;
    m_callbacks = std::move(callbacks);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = &LaunchpadWindow::WndProc;
    wc.lpszClassName = kLaunchpadClass;
    RegisterClassExW(&wc);

    m_hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kLaunchpadClass,
                             L"MacDockLaunchpad", WS_POPUP, 0, 0, 800, 600, nullptr, nullptr, hInst, this);
    if (!m_hwnd) return;

    const BOOL enableBackdrop = TRUE;
    DwmSetWindowAttribute(m_hwnd, DWMWA_USE_HOSTBACKDROPBRUSH, &enableBackdrop, sizeof(enableBackdrop));
    m_glass.Attach(m_hwnd, host, gfx, true);
}

void LaunchpadWindow::EnsureAppsScanned(const std::vector<DockItemConfig>& pinned) {
    if (m_scanned) return;
    m_scanned = true;

    std::vector<AppEntry> scannedApps;
    std::unordered_set<std::wstring> seenNames;

    auto addApp = [&](const std::wstring& name, const std::wstring& target, const std::wstring& args) {
        if (name.empty() || target.empty()) return;
        const std::wstring lower = AppResolver::NormalizeLower(name);
        if (IsNoiseAppName(lower)) return;
        if (!seenNames.insert(lower).second) return;

        AppEntry e;
        e.name = name;
        e.nameLower = lower;
        e.pinyinInitials = ExtractPinyinInitials(name);
        e.target = target;
        e.args = args;
        const std::filesystem::path tp(Str::ExpandEnv(target));
        e.targetStemLower = AppResolver::NormalizeLower(tp.stem().wstring());
        scannedApps.push_back(std::move(e));
    };

    for (const auto& p : pinned) {
        addApp(p.name, p.target, p.args);
    }

    {
        winrt::com_ptr<IShellItem> appsFolder;
        if (SUCCEEDED(SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr,
                                           IID_PPV_ARGS(appsFolder.put()))) &&
            appsFolder) {
            winrt::com_ptr<IEnumShellItems> enumerator;
            if (SUCCEEDED(appsFolder->BindToHandler(nullptr, BHID_EnumItems,
                                                    IID_PPV_ARGS(enumerator.put()))) &&
                enumerator) {
                PROPERTYKEY pkAumid{};
                pkAumid.fmtid = {0x9F4C2855, 0x9F79, 0x4B39, {0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3}};
                pkAumid.pid = 5;

                winrt::com_ptr<IShellItem> child;
                ULONG fetched = 0;
                while (enumerator->Next(1, child.put(), &fetched) == S_OK && fetched == 1) {
                    PWSTR dispName = nullptr;
                    std::wstring name;
                    if (SUCCEEDED(child->GetDisplayName(SIGDN_NORMALDISPLAY, &dispName)) && dispName) {
                        name = dispName;
                        CoTaskMemFree(dispName);
                    }
                    std::wstring target;
                    winrt::com_ptr<IShellItem2> item2;
                    if (SUCCEEDED(child->QueryInterface(IID_PPV_ARGS(item2.put()))) && item2) {
                        PWSTR aumid = nullptr;
                        if (SUCCEEDED(item2->GetString(pkAumid, &aumid)) && aumid && *aumid) {
                            target = std::wstring(L"shell:AppsFolder\\") + aumid;
                            CoTaskMemFree(aumid);
                        }
                    }
                    if (!name.empty() && !target.empty()) {
                        addApp(name, target, L"");
                    }
                    child = nullptr;
                    if (scannedApps.size() >= 380) break;
                }
            }
        }
    }

    auto scanFolder = [&](REFKNOWNFOLDERID id) {
        const std::wstring dir = Str::KnownFolder(id);
        if (dir.empty()) return;
        std::error_code ec;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(
                 std::filesystem::path(dir), std::filesystem::directory_options::skip_permission_denied, ec)) {
            if (ec) break;
            if (!entry.is_regular_file(ec)) continue;
            const std::wstring ext = AppResolver::NormalizeLower(entry.path().extension().wstring());
            if (ext != L".lnk") continue;
            addApp(entry.path().stem().wstring(), entry.path().wstring(), L"");
            if (scannedApps.size() >= 480) break;
        }
    };

    scanFolder(FOLDERID_CommonPrograms);
    scanFolder(FOLDERID_Programs);

    std::sort(scannedApps.begin(), scannedApps.end(),
              [](const AppEntry& a, const AppEntry& b) { return a.nameLower < b.nameLower; });

    {
        std::lock_guard<std::mutex> lock(m_iconMutex);
        m_allApps = std::move(scannedApps);
    }

    StartBackgroundIconLoader();
}

void LaunchpadWindow::StartBackgroundIconLoader() {
    bool exp = false;
    if (!m_bgLoading.compare_exchange_strong(exp, true)) return;

    const int iconPx = mathx::Clamp(static_cast<int>(std::lround(96.0f * m_dpiScale)), 80, 160);
    const bool useMac = m_useMacIcons;
    HWND notifyHwnd = m_hwnd;

    std::thread([this, iconPx, useMac, notifyHwnd]() {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        size_t idx = 0;
        while (!m_shuttingDown.load()) {
            std::wstring target, name;
            bool already = false;
            {
                std::lock_guard<std::mutex> lock(m_iconMutex);
                if (idx >= m_allApps.size()) break;
                already = m_allApps[idx].iconReady;
                target = m_allApps[idx].target;
                name = m_allApps[idx].name;
            }
            if (!already) {
                IconBitmap bmp;
                bool macRep = false;
                if (useMac) {
                    bmp = MacAppIcons::TryRenderForTarget(target, name, iconPx);
                    if (!bmp.Empty()) macRep = true;
                }
                if (bmp.Empty()) {
                    bmp = IconExtractor::Extract(target, iconPx);
                }
                const bool needPlate = !macRep && NeedsMacSquircleBacking(bmp);
                {
                    std::lock_guard<std::mutex> lock(m_iconMutex);
                    if (idx < m_allApps.size()) {
                        m_allApps[idx].icon = std::move(bmp);
                        m_allApps[idx].isMacReplaced = macRep;
                        m_allApps[idx].needsSquirclePlate = needPlate;
                        m_allApps[idx].iconReady = true;
                    }
                }
                if ((idx % 12 == 11) && notifyHwnd && IsWindow(notifyHwnd)) {
                    PostMessageW(notifyHwnd, kMsgIconsUpdated, 0, 0);
                }
            }
            ++idx;
        }
        if (notifyHwnd && IsWindow(notifyHwnd) && !m_shuttingDown.load()) {
            PostMessageW(notifyHwnd, kMsgIconsUpdated, 1, 0);
        }
        CoUninitialize();
        m_bgLoading.store(false);
    }).detach();
}

void LaunchpadWindow::Toggle(const std::vector<DockItemConfig>& pinned, HMONITOR monitor, float dpiScale,
                             const Theme& theme, bool useMacIcons) {
    if (m_visible) {
        Hide();
        return;
    }
    if (!m_hwnd) return;

    if (useMacIcons != m_useMacIcons) {
        m_useMacIcons = useMacIcons;
        std::lock_guard<std::mutex> lock(m_iconMutex);
        for (auto& a : m_allApps) {
            a.iconReady = false;
            a.gpuBitmap = nullptr;
        }
    }

    m_theme = theme;
    m_dpiScale = std::max(1.0f, dpiScale);
    m_query.clear();
    m_toastText.clear();
    m_page = 0;
    m_hoverCell = -1;
    m_searchFocused = true;
    m_caretBlinkOn = true;

    EnsureAppsScanned(pinned);
    if (!m_bgLoading.load()) StartBackgroundIconLoader();

    HMONITOR mon = monitor ? monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);
    m_monLeftPx = mi.rcMonitor.left;
    m_monTopPx = mi.rcMonitor.top;
    const int winW = std::max(480, static_cast<int>(mi.rcMonitor.right - mi.rcMonitor.left));
    const int winH = std::max(360, static_cast<int>(mi.rcMonitor.bottom - mi.rcMonitor.top));
    m_widthDip = static_cast<float>(winW) / m_dpiScale;
    m_heightDip = static_cast<float>(winH) / m_dpiScale;

    // 沉浸深色重度毛玻璃全屏背景（macOS Sequoia 原生模糊遮罩质感）
    m_glass.ConfigureFullWindow(winW, winH, m_dpiScale, m_theme, 38.0f, 0.50f);
    m_searchFmt = m_glass.CreateTextFormat(13.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_labelFmt = m_glass.CreateTextFormat(12.2f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_CENTER, true);
    m_hintFmt = m_glass.CreateTextFormat(11.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, true);

    m_openScale.Snap(0.94f);
    m_openScale.target = 1.0f;
    m_pageOffsetDip.Snap(0.0f);
    m_pageOffsetDip.target = 0.0f;

    RebuildFiltered();
    RebuildPageSlots();
    Redraw();

    SetWindowPos(m_hwnd, HWND_TOPMOST, mi.rcMonitor.left, mi.rcMonitor.top, winW, winH, SWP_SHOWWINDOW);
    SetForegroundWindow(m_hwnd);
    SetFocus(m_hwnd);
    SetTimer(m_hwnd, kTimerLpAnim, 16, nullptr);
    SetTimer(m_hwnd, kTimerLpCaret, 520, nullptr);
    m_visible = true;
}

void LaunchpadWindow::Hide() {
    if (!m_visible) return;
    m_visible = false;
    m_suppressDeactivateHide = false;
    if (m_contextMenu && m_contextMenu->IsVisible()) m_contextMenu->Hide();
    KillTimer(m_hwnd, kTimerLpAnim);
    KillTimer(m_hwnd, kTimerLpCaret);
    ShowWindow(m_hwnd, SW_HIDE);
    m_pageSlots.clear();
    // 重要：保留已提取的图标缓存与 GPU 纹理，下次按快捷键/点图标 0 毫秒瞬间秒开！
    m_glass.ReleaseSurfaces();
}

int LaunchpadWindow::TotalPages() const {
    if (m_filtered.empty()) return 1;
    return static_cast<int>((m_filtered.size() + kPerPage - 1) / kPerPage);
}

void LaunchpadWindow::RebuildFiltered() {
    m_filtered.clear();
    const std::wstring qLower = AppResolver::NormalizeLower(m_query);
    std::lock_guard<std::mutex> lock(m_iconMutex);
    for (size_t i = 0; i < m_allApps.size(); ++i) {
        const auto& a = m_allApps[i];
        if (qLower.empty() || a.nameLower.find(qLower) != std::wstring::npos ||
            a.targetStemLower.find(qLower) != std::wstring::npos ||
            (!a.pinyinInitials.empty() && a.pinyinInitials.find(qLower) != std::wstring::npos)) {
            m_filtered.push_back(i);
        }
    }
    m_page = std::clamp(m_page, 0, std::max(0, TotalPages() - 1));
}

void LaunchpadWindow::RebuildPageSlots() {
    m_pageSlots.clear();
    const size_t start = static_cast<size_t>(m_page) * kPerPage;
    const size_t end = std::min(m_filtered.size(), start + kPerPage);

    const float gridW = std::min(m_widthDip - 180.0f, 1140.0f);
    const float gridH = std::min(m_heightDip - 224.0f, 620.0f);
    const float cellW = gridW / static_cast<float>(kCols);
    const float cellH = gridH / static_cast<float>(kRows);
    const float startX = (m_widthDip - gridW) * 0.5f;
    const float startY = 108.0f + std::max(0.0f, (m_heightDip - 224.0f - gridH) * 0.5f);

    // 优先保证当前可见页前 35 个图标就绪（若后台线程尚未扫到此处）
    const int iconPx = mathx::Clamp(static_cast<int>(std::lround(96.0f * m_dpiScale)), 80, 160);
    for (size_t i = start; i < end; ++i) {
        const size_t appIdx = m_filtered[i];
        {
            std::lock_guard<std::mutex> lock(m_iconMutex);
            auto& app = m_allApps[appIdx];
            if (!app.iconReady) {
                if (m_useMacIcons) {
                    app.icon = MacAppIcons::TryRenderForTarget(app.target, app.name, iconPx);
                    app.isMacReplaced = !app.icon.Empty();
                }
                if (app.icon.Empty()) {
                    app.icon = IconExtractor::Extract(app.target, iconPx);
                }
                app.needsSquirclePlate = !app.isMacReplaced && NeedsMacSquircleBacking(app.icon);
                app.iconReady = true;
            }
        }

        const size_t local = i - start;
        const int r = static_cast<int>(local) / kCols;
        const int c = static_cast<int>(local) % kCols;
        CellSlot slot;
        slot.appIndex = appIdx;
        slot.xDip = startX + c * cellW;
        slot.yDip = startY + r * cellH;
        slot.wDip = cellW;
        slot.hDip = cellH;
        m_pageSlots.push_back(slot);
    }
}

void LaunchpadWindow::StepAnim() {
    if (!m_visible) return;
    const SpringParams sp = SpringParams::FromResponse(0.22f, 0.86f);
    bool anim = false;
    anim |= m_openScale.Step(0.016f, sp, 0.001f);
    anim |= m_pageOffsetDip.Step(0.016f, sp, 0.25f);
    Redraw();
    if (!anim) {
        KillTimer(m_hwnd, kTimerLpAnim);
    }
}

void LaunchpadWindow::Redraw() {
    const float s = m_dpiScale;
    m_glass.DrawForeground([&](ID2D1DeviceContext* ctx) {
        ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

        winrt::com_ptr<ID2D1SolidColorBrush> whiteB, dimB, shadowTxtB, searchBg, searchBorder, focusBorder,
            dotB, dotActiveB, accentB, greenB, plateBg, plateRim, plateShadow;
        ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.98f), whiteB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.62f), dimB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 0.58f), shadowTxtB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, m_searchFocused ? 0.18f : 0.12f), searchBg.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.30f), searchBorder.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(0.32f, 0.68f, 1.0f, 0.92f), focusBorder.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.32f), dotB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.96f), dotActiveB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.96f), accentB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(48 / 255.0f, 209 / 255.0f, 88 / 255.0f, 0.96f), greenB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(0.96f, 0.97f, 1.0f, 0.95f), plateBg.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.65f), plateRim.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 0.24f), plateShadow.put());

        // 1. 顶部交互式 macOS 搜索胶囊框（带放大镜、输入光标与 × 清除按钮）
        const float sbW = kSearchBoxWDip * s;
        const float sbH = kSearchBoxHDip * s;
        const float sbX = (m_widthDip * s - sbW) * 0.5f;
        const float sbY = kSearchBoxYDip * s;
        const D2D1_ROUNDED_RECT sbRR =
            D2D1::RoundedRect(D2D1::RectF(sbX, sbY, sbX + sbW, sbY + sbH), 10.0f * s, 10.0f * s);
        ctx->FillRoundedRectangle(sbRR, searchBg.get());
        ctx->DrawRoundedRectangle(sbRR, m_searchFocused ? focusBorder.get() : searchBorder.get(),
                                  (m_searchFocused ? 1.5f : 1.0f) * s);

        MacIcons::DrawSearch(ctx, sbX + 18.0f * s, sbY + sbH * 0.5f, 14.5f * s, dimB.get());

        if (m_searchFmt) {
            std::wstring shown;
            if (m_query.empty()) {
                shown = m_searchFocused && m_caretBlinkOn ? L"|搜索应用（支持中英文 / 拼音首字母）"
                                                          : L"搜索应用（支持中英文 / 拼音首字母）";
            } else {
                shown = m_query + (m_searchFocused && m_caretBlinkOn ? L"|" : L"");
            }
            ctx->DrawTextW(shown.c_str(), static_cast<UINT32>(shown.size()), m_searchFmt.get(),
                           D2D1::RectF(sbX + 34.0f * s, sbY, sbX + sbW - 30.0f * s, sbY + sbH),
                           m_query.empty() ? dimB.get() : whiteB.get());
        }

        // 右侧一键清空 × 按钮
        if (!m_query.empty()) {
            const float cx = sbX + sbW - 16.0f * s;
            const float cy = sbY + sbH * 0.5f;
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 7.5f * s, 7.5f * s), searchBorder.get());
            const float d = 3.0f * s;
            ctx->DrawLine(D2D1::Point2F(cx - d, cy - d), D2D1::Point2F(cx + d, cy + d), whiteB.get(), 1.4f * s);
            ctx->DrawLine(D2D1::Point2F(cx + d, cy - d), D2D1::Point2F(cx - d, cy + d), whiteB.get(), 1.4f * s);
        }

        if (!m_toastText.empty() && m_hintFmt) {
            ctx->DrawTextW(m_toastText.c_str(), static_cast<UINT32>(m_toastText.size()), m_hintFmt.get(),
                           D2D1::RectF(0.0f, 78.0f * s, m_widthDip * s, 98.0f * s), greenB.get());
        }

        // 2. 应用网格（整体缩放与翻页滑动变换 + GPU 纹理直绘，60-240Hz 零卡顿！）
        const float centerPxX = m_widthDip * 0.5f * s;
        const float centerPxY = m_heightDip * 0.5f * s;
        const float sc = m_openScale.value;
        const float slidePx = m_pageOffsetDip.value * s;
        ctx->SetTransform(D2D1::Matrix3x2F::Scale(sc, sc, D2D1::Point2F(centerPxX, centerPxY)) *
                          D2D1::Matrix3x2F::Translation(slidePx, 0.0f));

        const auto bmpProps = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));

        if (m_pageSlots.empty() && m_hintFmt) {
            const std::wstring emptyTxt = L"未找到匹配「" + m_query + L"」的应用";
            ctx->DrawTextW(emptyTxt.c_str(), static_cast<UINT32>(emptyTxt.size()), m_hintFmt.get(),
                           D2D1::RectF(0.0f, centerPxY - 20.0f * s, m_widthDip * s, centerPxY + 20.0f * s),
                           dimB.get());
        }

        std::lock_guard<std::mutex> lock(m_iconMutex);
        for (size_t i = 0; i < m_pageSlots.size(); ++i) {
            const auto& slot = m_pageSlots[i];
            if (slot.appIndex >= m_allApps.size()) continue;
            auto& app = m_allApps[slot.appIndex];
            const bool hov = (static_cast<int>(i) == m_hoverCell);
            const bool pinned = m_callbacks.isPinned && m_callbacks.isPinned(app.target);

            const float cx = (slot.xDip + slot.wDip * 0.5f) * s;
            const float iconSz = (hov ? 74.0f : 68.0f) * s;
            const float iconY = (slot.yDip + 12.0f) * s - (hov ? 3.5f * s : 0.0f);

            // 首次上屏时创建并常驻缓存 ID2D1Bitmap1，后续悬停与翻页零上传开销
            if (!app.gpuBitmap && !app.icon.Empty()) {
                ctx->CreateBitmap(
                    D2D1::SizeU(static_cast<UINT32>(app.icon.width), static_cast<UINT32>(app.icon.height)),
                    app.icon.bgra.data(), static_cast<UINT32>(app.icon.width) * 4, bmpProps,
                    app.gpuBitmap.put());
            }

            if (app.needsSquirclePlate) {
                // 为不规则小尺寸旧版 Win32 图标包裹统一 macOS 珠光白超椭圆圆角底托与立体投影
                const float pPad = iconSz * 0.08f;
                const float pRad = iconSz * 0.225f;
                const D2D1_RECT_F pRc =
                    D2D1::RectF(cx - iconSz * 0.5f + pPad, iconY + pPad, cx + iconSz * 0.5f - pPad,
                                iconY + iconSz - pPad);
                ctx->FillRoundedRectangle(
                    D2D1::RoundedRect(
                        D2D1::RectF(pRc.left, pRc.top + 3.0f * s, pRc.right, pRc.bottom + 3.5f * s), pRad,
                        pRad),
                    plateShadow.get());
                ctx->FillRoundedRectangle(D2D1::RoundedRect(pRc, pRad, pRad), plateBg.get());
                ctx->DrawRoundedRectangle(D2D1::RoundedRect(pRc, pRad, pRad), plateRim.get(), 1.0f * s);

                if (app.gpuBitmap) {
                    const float innerSz = iconSz * 0.58f;
                    const D2D1_RECT_F dst{cx - innerSz * 0.5f, iconY + (iconSz - innerSz) * 0.5f,
                                          cx + innerSz * 0.5f, iconY + (iconSz + innerSz) * 0.5f};
                    ctx->DrawBitmap(app.gpuBitmap.get(), &dst, 1.0f,
                                    D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                }
            } else if (app.gpuBitmap) {
                // 原生高清超椭圆图标：带柔和底投影直接渲染，无廉价灰色悬停方框
                if (!app.isMacReplaced) {
                    const float shSz = iconSz * 0.80f;
                    ctx->FillRoundedRectangle(
                        D2D1::RoundedRect(
                            D2D1::RectF(cx - shSz * 0.5f, iconY + iconSz * 0.14f, cx + shSz * 0.5f,
                                        iconY + iconSz * 0.94f),
                            iconSz * 0.20f, iconSz * 0.20f),
                        plateShadow.get());
                }
                const D2D1_RECT_F dst{cx - iconSz * 0.5f, iconY, cx + iconSz * 0.5f, iconY + iconSz};
                ctx->DrawBitmap(app.gpuBitmap.get(), &dst, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
            }

            // 已固定在 Dock 的应用右上角微光蓝点提示
            if (pinned) {
                ctx->FillEllipse(
                    D2D1::Ellipse(D2D1::Point2F(cx + iconSz * 0.40f, iconY + iconSz * 0.14f), 3.6f * s,
                                  3.6f * s),
                    accentB.get());
            }

            // 应用名称（带 1px 柔和文字阴影，浅色壁纸下同样清晰锐利）
            if (m_labelFmt) {
                const float lblTop = (slot.yDip + 84.0f) * s;
                const float lblBot = (slot.yDip + slot.hDip - 2.0f) * s;
                const D2D1_RECT_F shTr =
                    D2D1::RectF((slot.xDip + 6.0f) * s, lblTop + 1.2f * s,
                                (slot.xDip + slot.wDip - 6.0f) * s, lblBot + 1.2f * s);
                const D2D1_RECT_F tr = D2D1::RectF((slot.xDip + 6.0f) * s, lblTop,
                                                   (slot.xDip + slot.wDip - 6.0f) * s, lblBot);
                ctx->DrawTextW(app.name.c_str(), static_cast<UINT32>(app.name.size()), m_labelFmt.get(), shTr,
                               shadowTxtB.get());
                ctx->DrawTextW(app.name.c_str(), static_cast<UINT32>(app.name.size()), m_labelFmt.get(), tr,
                               whiteB.get());
            }
        }

        ctx->SetTransform(D2D1::Matrix3x2F::Identity());

        // 3. 底部分页指示圆点与操作说明
        const int pages = TotalPages();
        if (pages > 1) {
            const float dotGap = 14.0f * s;
            const float totalW = (pages - 1) * dotGap;
            const float baseX = (m_widthDip * s - totalW) * 0.5f;
            const float dotY = (m_heightDip - 60.0f) * s;
            for (int p = 0; p < pages; ++p) {
                const float r = (p == m_page ? 4.2f : 3.2f) * s;
                ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(baseX + p * dotGap, dotY), r, r),
                                 p == m_page ? dotActiveB.get() : dotB.get());
            }
        }

        if (m_hintFmt) {
            const wchar_t* hint =
                L"左键打开应用  ·  右键图标弹出「打开 / 打开文件所在位置 / 固定到程序坞 / 卸载」菜单  ·  滚轮翻页";
            ctx->DrawTextW(hint, static_cast<UINT32>(wcslen(hint)), m_hintFmt.get(),
                           D2D1::RectF(0.0f, (m_heightDip - 38.0f) * s, m_widthDip * s,
                                       (m_heightDip - 14.0f) * s),
                           dimB.get());
        }
    });
}

int LaunchpadWindow::HitTestCell(float dipX, float dipY) const {
    for (size_t i = 0; i < m_pageSlots.size(); ++i) {
        const auto& c = m_pageSlots[i];
        if (dipX >= c.xDip + 6.0f && dipX <= c.xDip + c.wDip - 6.0f && dipY >= c.yDip + 4.0f &&
            dipY <= c.yDip + c.hDip - 4.0f) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool LaunchpadWindow::IsPointInSearchBox(float dipX, float dipY, bool& outHitClear) const {
    outHitClear = false;
    const float sbX = (m_widthDip - kSearchBoxWDip) * 0.5f;
    if (dipX >= sbX && dipX <= sbX + kSearchBoxWDip && dipY >= kSearchBoxYDip &&
        dipY <= kSearchBoxYDip + kSearchBoxHDip) {
        if (!m_query.empty() && dipX >= sbX + kSearchBoxWDip - 30.0f) {
            outHitClear = true;
        }
        return true;
    }
    return false;
}

void LaunchpadWindow::ShowAppContextMenu(size_t appIdx, int screenX, int screenY) {
    if (!m_contextMenu) return;

    std::wstring name, target, args;
    {
        std::lock_guard<std::mutex> lock(m_iconMutex);
        if (appIdx >= m_allApps.size()) return;
        name = m_allApps[appIdx].name;
        target = m_allApps[appIdx].target;
        args = m_allApps[appIdx].args;
    }

    const bool pinned = m_callbacks.isPinned && m_callbacks.isPinned(target);
    std::vector<ContextMenuItem> menu = {
        {1, L"打开「" + name + L"」", true, false, false, false},
        {2, L"打开文件所在位置", true, false, false, false},
        ContextMenuItem::Separator(),
        {3, pinned ? L"从程序坞 (Dock) 取消固定" : L"固定到程序坞 (Dock)", true, pinned, false, false},
        ContextMenuItem::Separator(),
        {4, L"卸载「" + name + L"」…", true, false, true, false},
    };

    // 弹出右键毛玻璃菜单时保持启动台开启，方便连续固定管理或直接选择卸载/打开位置
    m_suppressDeactivateHide = true;
    m_contextMenu->Show(screenX, screenY, menu, m_theme, m_dpiScale,
                        [this, name, target, args](int id) {
                            m_suppressDeactivateHide = false;
                            if (id == 1) {
                                Hide();
                                Launcher::LaunchAsync(target, args);
                            } else if (id == 2) {
                                Hide();
                                Launcher::OpenFileLocation(target);
                            } else if (id == 3 && m_callbacks.onTogglePin) {
                                const bool nowPin = m_callbacks.onTogglePin({name, target, args, L""});
                                m_toastText = nowPin ? (L"已固定「" + name + L"」到程序坞")
                                                     : (L"已从程序坞取消固定「" + name + L"」");
                                if (m_visible) {
                                    SetForegroundWindow(m_hwnd);
                                    SetFocus(m_hwnd);
                                    Redraw();
                                }
                            } else if (id == 4) {
                                Hide();
                                Launcher::UninstallApp(name, target, nullptr);
                            }
                        });
}

LRESULT CALLBACK LaunchpadWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    LaunchpadWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<LaunchpadWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<LaunchpadWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleMessage(hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT LaunchpadWindow::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == kMsgIconsUpdated) {
        if (m_visible) Redraw();
        return 0;
    }

    switch (msg) {
        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE && !m_suppressDeactivateHide) {
                Hide();
            }
            return 0;

        case WM_TIMER:
            if (wParam == kTimerLpAnim) {
                StepAnim();
            } else if (wParam == kTimerLpCaret && m_visible && m_searchFocused) {
                m_caretBlinkOn = !m_caretBlinkOn;
                Redraw();
            }
            return 0;

        case WM_IME_STARTCOMPOSITION: {
            if (HIMC himc = ImmGetContext(hwnd)) {
                COMPOSITIONFORM cf{};
                cf.dwStyle = CFS_POINT;
                const float sbX = (m_widthDip - kSearchBoxWDip) * 0.5f;
                cf.ptCurrentPos = {static_cast<LONG>((sbX + 36.0f) * m_dpiScale),
                                   static_cast<LONG>((kSearchBoxYDip + kSearchBoxHDip + 4.0f) * m_dpiScale)};
                ImmSetCompositionWindow(himc, &cf);
                ImmReleaseContext(hwnd, himc);
            }
            break;
        }

        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) {
                if (!m_query.empty()) {
                    m_query.clear();
                    m_page = 0;
                    m_hoverCell = -1;
                    RebuildFiltered();
                    RebuildPageSlots();
                    Redraw();
                } else {
                    Hide();
                }
                return 0;
            }
            if (wParam == VK_LEFT && m_page > 0) {
                --m_page;
                m_hoverCell = -1;
                m_pageOffsetDip.Snap(-96.0f);
                m_pageOffsetDip.target = 0.0f;
                RebuildPageSlots();
                SetTimer(hwnd, kTimerLpAnim, 16, nullptr);
                Redraw();
                return 0;
            }
            if (wParam == VK_RIGHT && m_page + 1 < TotalPages()) {
                ++m_page;
                m_hoverCell = -1;
                m_pageOffsetDip.Snap(96.0f);
                m_pageOffsetDip.target = 0.0f;
                RebuildPageSlots();
                SetTimer(hwnd, kTimerLpAnim, 16, nullptr);
                Redraw();
                return 0;
            }
            if (wParam == VK_RETURN && !m_pageSlots.empty()) {
                std::wstring target, args;
                {
                    std::lock_guard<std::mutex> lock(m_iconMutex);
                    const auto& app = m_allApps[m_pageSlots.front().appIndex];
                    target = app.target;
                    args = app.args;
                }
                Hide();
                Launcher::LaunchAsync(target, args);
                return 0;
            }
            if (wParam == VK_BACK && !m_query.empty()) {
                PopLastCodePoint(m_query);
                m_page = 0;
                m_hoverCell = -1;
                m_searchFocused = true;
                m_caretBlinkOn = true;
                RebuildFiltered();
                RebuildPageSlots();
                Redraw();
                return 0;
            }
            // 支持 Ctrl+V 粘贴应用名到启动台搜索框
            if (wParam == 'V' && (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
                if (OpenClipboard(hwnd)) {
                    if (HANDLE hData = GetClipboardData(CF_UNICODETEXT)) {
                        if (const auto* wtxt = static_cast<const wchar_t*>(GlobalLock(hData))) {
                            for (size_t i = 0; wtxt[i] && m_query.size() < 42; ++i) {
                                if (wtxt[i] >= 32 && wtxt[i] != L'\r' && wtxt[i] != L'\n') {
                                    m_query.push_back(wtxt[i]);
                                }
                            }
                            GlobalUnlock(hData);
                        }
                    }
                    CloseClipboard();
                    m_page = 0;
                    m_searchFocused = true;
                    RebuildFiltered();
                    RebuildPageSlots();
                    Redraw();
                }
                return 0;
            }
            break;

        case WM_CHAR: {
            const wchar_t ch = static_cast<wchar_t>(wParam);
            if (ch >= 32 && ch != 127 && m_query.size() < 42) {
                m_query.push_back(ch);
                m_page = 0;
                m_hoverCell = -1;
                m_searchFocused = true;
                m_caretBlinkOn = true;
                RebuildFiltered();
                RebuildPageSlots();
                Redraw();
            }
            return 0;
        }

        case WM_MOUSEWHEEL: {
            const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            const int next = std::clamp(m_page + (delta < 0 ? 1 : -1), 0, std::max(0, TotalPages() - 1));
            if (next != m_page) {
                const bool forward = (next > m_page);
                m_page = next;
                m_hoverCell = -1;
                m_pageOffsetDip.Snap(forward ? 92.0f : -92.0f);
                m_pageOffsetDip.target = 0.0f;
                RebuildPageSlots();
                SetTimer(hwnd, kTimerLpAnim, 16, nullptr);
                Redraw();
            }
            return 0;
        }

        case WM_MOUSEMOVE: {
            const float dipX = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale;
            const float dipY = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale;
            bool dummyClear = false;
            if (IsPointInSearchBox(dipX, dipY, dummyClear)) {
                SetCursor(LoadCursorW(nullptr, dummyClear ? IDC_HAND : IDC_IBEAM));
                if (m_hoverCell != -1) {
                    m_hoverCell = -1;
                    Redraw();
                }
                return 0;
            }
            const int hit = HitTestCell(dipX, dipY);
            SetCursor(LoadCursorW(nullptr, hit >= 0 ? IDC_HAND : IDC_ARROW));
            if (hit != m_hoverCell) {
                m_hoverCell = hit;
                Redraw();
            }
            return 0;
        }

        case WM_RBUTTONUP: {
            const float dipX = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale;
            const float dipY = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale;
            const int hit = HitTestCell(dipX, dipY);
            if (hit >= 0 && static_cast<size_t>(hit) < m_pageSlots.size()) {
                POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                ClientToScreen(hwnd, &pt);
                ShowAppContextMenu(m_pageSlots[hit].appIndex, pt.x, pt.y);
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            if (m_contextMenu && m_contextMenu->IsVisible()) {
                m_contextMenu->Hide();
                m_suppressDeactivateHide = false;
                return 0;
            }

            const float dipX = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale;
            const float dipY = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale;

            bool hitClear = false;
            if (IsPointInSearchBox(dipX, dipY, hitClear)) {
                m_searchFocused = true;
                m_caretBlinkOn = true;
                if (hitClear) {
                    m_query.clear();
                    m_page = 0;
                    RebuildFiltered();
                    RebuildPageSlots();
                }
                SetFocus(hwnd);
                Redraw();
                return 0;
            }

            const int hit = HitTestCell(dipX, dipY);
            if (hit >= 0 && static_cast<size_t>(hit) < m_pageSlots.size()) {
                std::wstring target, args;
                {
                    std::lock_guard<std::mutex> lock(m_iconMutex);
                    const auto& app = m_allApps[m_pageSlots[hit].appIndex];
                    target = app.target;
                    args = app.args;
                }
                Hide();
                Launcher::LaunchAsync(target, args);
            } else {
                Hide();
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
