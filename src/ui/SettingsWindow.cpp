#include "pch.h"

#include "core/MathUtil.h"
#include "render/CompositionHost.h"
#include "render/GraphicsDevice.h"
#include "render/LiquidGlass.h"
#include "shell/AutoStart.h"
#include "shell/Launcher.h"
#include "shell/MediaSession.h"
#include "ui/SettingsWindow.h"

#ifndef DWMWA_USE_HOSTBACKDROPBRUSH
#define DWMWA_USE_HOSTBACKDROPBRUSH 17
#endif

namespace {

constexpr wchar_t kSettingsClass[] = L"MacDockSettingsWindow";

// 左上角红黄绿三色按钮
constexpr int kCtrlClose = 1;
constexpr int kCtrlMinimize = 2;
constexpr int kCtrlZoomCenter = 3;
constexpr int kCtrlTabBase = 10;

// Sliders
constexpr int kCtrlIconSize = 101;
constexpr int kCtrlMagnification = 102;
constexpr int kCtrlCornerRadius = 103;
constexpr int kCtrlBlurRadius = 104;
constexpr int kCtrlGlassOpacity = 105;
constexpr int kCtrlStageMaxGroups = 106;
constexpr int kCtrlLaunchpadOpacity = 107;

// Segments
constexpr int kCtrlDockPosition = 201;
constexpr int kCtrlTaskbarMode = 202;
constexpr int kCtrlStageShortcut = 203;
constexpr int kCtrlWeatherCity = 204;
constexpr int kCtrlDockTheme = 205;
constexpr int kCtrlIndicatorStyle = 206;
constexpr int kCtrlIslandStyle = 207;
constexpr int kCtrlLaunchpadShortcut = 208;
constexpr int kCtrlSpotlightShortcut = 209;

// Toggles
constexpr int kCtrlFollowMonitor = 301;
constexpr int kCtrlSmartHide = 302;
constexpr int kCtrlHideFullscreen = 303;
constexpr int kCtrlShowUnpinned = 304;
constexpr int kCtrlShowDownloads = 305;
constexpr int kCtrlShowRecycle = 306;
constexpr int kCtrlWindowPreview = 307;
constexpr int kCtrlMinimizeAnim = 308;
constexpr int kCtrlBounce = 309;
constexpr int kCtrlTooltip = 310;
constexpr int kCtrlStageEnabled = 311;
constexpr int kCtrlStageAutoHide = 312;
constexpr int kCtrlReplaceAltTab = 322;
constexpr int kCtrlMenuBarEnabled = 313;
constexpr int kCtrlMenuBarReserve = 314;
constexpr int kCtrlNotifBanners = 323;
constexpr int kCtrlShowLaunchpad = 324;
constexpr int kCtrlShowDockMusic = 325;
constexpr int kCtrlShowDockTray = 326;
constexpr int kCtrlShowDockPower = 327;
constexpr int kCtrlUseMacIcons = 328;
constexpr int kCtrlTrafficLights = 329;
constexpr int kCtrlWidgetsEnabled = 315;
constexpr int kCtrlWidgetClock = 330;
constexpr int kCtrlWidgetWeather = 331;
constexpr int kCtrlWidgetCalendar = 332;
constexpr int kCtrlWidgetSysmon = 333;
constexpr int kCtrlWidgetNote = 334;
constexpr int kCtrlWidgetBattery = 335;
constexpr int kCtrlWidgetMusic = 336;
constexpr int kCtrlWidgetPomodoro = 337;
constexpr int kCtrlWidgetLaunchpad = 338;
constexpr int kCtrlIslandEnabled = 340;
constexpr int kCtrlIslandNotifs = 341;
constexpr int kCtrlSuppressNativeToast = 342;
constexpr int kCtrlGlobalHotkeys = 316;
constexpr int kCtrlHotCorners = 317;
constexpr int kCtrlAutoStart = 318;

// Action buttons
constexpr int kCtrlOpenControlCenter = 401;
constexpr int kCtrlOpenNotifCenter = 402;
constexpr int kCtrlOpenWifiSettings = 403;
constexpr int kCtrlOpenLaunchpad = 404;
constexpr int kCtrlOpenMissionControl = 405;
constexpr int kCtrlOpenConfig = 406;
constexpr int kCtrlRestoreDefaults = 407;
constexpr int kCtrlRestoreTaskbar = 408;
constexpr int kCtrlRestoreNativeAltTab = 409;
constexpr int kCtrlResetWidgets = 410;
constexpr int kCtrlRefreshWeather = 411;
constexpr int kCtrlAddDockItem = 412;
constexpr int kCtrlChooseMusicApp = 413;
constexpr int kCtrlResetMusicApp = 414;
constexpr int kCtrlOpenSpotlight = 415;

}  // namespace

SettingsWindow::~SettingsWindow() {
    if (m_hwnd) DestroyWindow(m_hwnd);
}

void SettingsWindow::Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx,
                                SettingsCallbacks callbacks) {
    m_callbacks = std::move(callbacks);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = &SettingsWindow::WndProc;
    wc.lpszClassName = kSettingsClass;
    RegisterClassExW(&wc);

    // 非置顶普通窗口（不设置 WS_EX_TOPMOST 与 WS_EX_TOOLWINDOW），支持最小化与跨桌面自然切换
    m_hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_APPWINDOW, kSettingsClass,
                             L"MacDock 偏好设置", WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU, 0, 0, 744, 684,
                             nullptr, nullptr, hInst, this);
    if (!m_hwnd) return;

    const BOOL enableBackdrop = TRUE;
    DwmSetWindowAttribute(m_hwnd, DWMWA_USE_HOSTBACKDROPBRUSH, &enableBackdrop, sizeof(enableBackdrop));
    m_glass.Attach(m_hwnd, host, gfx, true);
    BuildLayout();
}

void SettingsWindow::BuildLayout() {
    m_controls.clear();
    m_cardRects.clear();
    m_sectionHeaders.clear();
    m_infoLines.clear();

    // 左上角 1:1 macOS 红 / 黄 / 绿 三色窗口控制按钮
    m_controls.push_back({ControlKind::TrafficBtn, kCtrlClose, L"关闭", {15.0f, 15.0f, 13.0f, 13.0f},
                          {11.0f, 11.0f, 20.0f, 20.0f}, 0, 0, 0, 0, false, true});
    m_controls.push_back({ControlKind::TrafficBtn, kCtrlMinimize, L"最小化", {35.0f, 15.0f, 13.0f, 13.0f},
                          {31.0f, 11.0f, 20.0f, 20.0f}, 0, 0, 0, 1, false, true});
    m_controls.push_back({ControlKind::TrafficBtn, kCtrlZoomCenter, L"居中", {55.0f, 15.0f, 13.0f, 13.0f},
                          {51.0f, 11.0f, 20.0f, 20.0f}, 0, 0, 0, 2, false, true});

    static const wchar_t* kTabs[] = {
        L"程序坞与美化",
        L"窗口与台前调度",
        L"灵动岛与通知",
        L"桌面小组件 (9款)",
        L"启动台与快捷键",
    };
    float ty = 56.0f;
    for (int i = 0; i < 5; ++i) {
        const RectF rc{12.0f, ty, m_sidebarW - 24.0f, 36.0f};
        m_controls.push_back({ControlKind::TabBtn, kCtrlTabBase + i, kTabs[i], rc, rc, 0, 0, 0, 0, false, true});
        ty += 42.0f;
    }

    const float contentX = m_sidebarW + 18.0f;
    const float contentW = m_panelW - contentX - 18.0f;
    const float rowPad = 14.0f;
    float y = 20.0f;

    auto addSection = [&](const wchar_t* title) {
        m_sectionHeaders.push_back({title, y});
        y += 20.0f;
    };

    auto beginCard = [&]() -> float { return y; };
    auto endCard = [&](float startY) {
        m_cardRects.push_back({contentX, startY, contentW, y - startY});
        y += 12.0f;
    };

    auto addSlider = [&](int id, const wchar_t* label, float lo, float hi, float step) {
        const float rowH = 33.0f;
        const RectF row{contentX, y, contentW, rowH};
        const float trackX = contentX + 116.0f;
        const float trackW = contentW - 116.0f - 62.0f;
        m_controls.push_back({ControlKind::Slider, id, label, row, {trackX, y + 5.0f, trackW, rowH - 10.0f},
                              lo, hi, step});
        y += rowH;
    };

    auto addToggle = [&](int id, const wchar_t* label) {
        const float rowH = 32.0f;
        const RectF row{contentX, y, contentW, rowH};
        const RectF sw{contentX + contentW - rowPad - 40.0f, y + (rowH - 22.0f) * 0.5f, 40.0f, 22.0f};
        m_controls.push_back({ControlKind::Toggle, id, label, row, sw});
        y += rowH;
    };

    auto addSegments = [&](int id, const std::vector<const wchar_t*>& labels) {
        const float rowH = 36.0f;
        const float segPad = 8.0f;
        const float segW = (contentW - segPad * 2.0f) / static_cast<float>(labels.size());
        for (size_t i = 0; i < labels.size(); ++i) {
            const RectF r{contentX + segPad + segW * static_cast<float>(i), y + 4.0f, segW, rowH - 8.0f};
            m_controls.push_back({ControlKind::Segment, id, labels[i], r, r, 0, 0, 0, static_cast<int>(i)});
        }
        y += rowH;
    };

    auto addActionPair = [&](int id1, const wchar_t* lbl1, bool pri1, int id2, const wchar_t* lbl2,
                             bool pri2) {
        const float gap = 10.0f;
        const float btnW = (contentW - gap) * 0.5f;
        const RectF r1{contentX, y, btnW, 33.0f};
        const RectF r2{contentX + btnW + gap, y, btnW, 33.0f};
        m_controls.push_back({ControlKind::ActionBtn, id1, lbl1, r1, r1, 0, 0, 0, 0, pri1});
        m_controls.push_back({ControlKind::ActionBtn, id2, lbl2, r2, r2, 0, 0, 0, 0, pri2});
        y += 42.0f;
    };

    if (m_activeTab == 0) {
        // ---- Tab 0: 程序坞与外观美化 ----
        addSection(L"Dock 外观美化主题与运行指示器样式");
        float cTheme = beginCard();
        addSegments(kCtrlDockTheme, {L"冰晶玻璃", L"黑曜石", L"凝霜白", L"赛博极光", L"无底托悬浮"});
        addSegments(kCtrlIndicatorStyle, {L"经典圆点指示", L"流光胶囊指示", L"隐藏运行指示点"});
        addToggle(kCtrlUseMacIcons, L"将 Windows 系统自带图标自动替换为 1:1 macOS 原生图标");
        endCard(cTheme);

        addActionPair(kCtrlAddDockItem, L"+ 添加应用或文件到 Dock…", true, kCtrlOpenLaunchpad,
                      L"打开启动台自由增删应用", false);

        addSection(L"尺寸、鱼眼放大与液态毛玻璃材质");
        float c0 = beginCard();
        addSlider(kCtrlIconSize, L"图标大小", 32.0f, 76.0f, 1.0f);
        addSlider(kCtrlMagnification, L"放大倍率", 1.0f, 2.2f, 0.05f);
        addSlider(kCtrlCornerRadius, L"底托圆角", 6.0f, 30.0f, 1.0f);
        addSlider(kCtrlBlurRadius, L"模糊半径", 8.0f, 40.0f, 1.0f);
        addSlider(kCtrlGlassOpacity, L"背景浓度", 0.15f, 0.85f, 0.02f);
        endCard(c0);

        addSection(L"点击 Dock 音乐图标调起的默认音乐软件（网易云双引擎实时歌词）");
        float cMusic = beginCard();
        y += 7.0f;
        const std::wstring musicName =
            !m_config.preferredMusicAppName.empty()
                ? (L"• 当前指定音乐软件：" + m_config.preferredMusicAppName)
                : (L"• 当前自动识别音乐软件：" +
                   MediaSession::DetectInstalledMusicPlayerName(m_config.preferredMusicApp));
        m_infoLines.push_back({musicName, y, false});
        y += 24.0f;
        endCard(cMusic);
        addActionPair(kCtrlChooseMusicApp, L"选择关联音乐软件 (.exe)...", true, kCtrlResetMusicApp,
                      L"恢复自动识别网易云音乐", false);

        addSection(L"屏幕位置、任务栏联动与内置模块");
        float c1 = beginCard();
        addSegments(kCtrlDockPosition, {L"底部停靠", L"左侧停靠", L"右侧停靠"});
        addSegments(kCtrlTaskbarMode, {L"保留任务栏", L"避让工作区", L"彻底隐藏防唤起"});
        addToggle(kCtrlShowLaunchpad, L"左侧显示「启动台」图标");
        addToggle(kCtrlShowDockMusic, L"整合「音乐与同步歌词」胶囊（点击打开播放器，悬停控台）");
        addToggle(kCtrlShowDockTray, L"右侧显示「后台常驻应用托盘」抽屉");
        addToggle(kCtrlShowDockPower, L"右侧显示「电源中心」（锁屏 / 睡眠 / 重启 / 关机）");
        addToggle(kCtrlWindowPreview, L"悬停运行中应用弹出 DWM 实时窗口缩略图");
        addToggle(kCtrlShowDownloads, L"右侧显示「下载」堆栈与未固定运行中应用");
        addToggle(kCtrlSmartHide, L"窗口靠近时智能自动隐藏 Dock");
        endCard(c1);
    } else if (m_activeTab == 1) {
        // ---- Tab 1: 窗口红黄绿控制、神奇最小化与 3D 台前调度 ----
        addSection(L"macOS 窗口左上角红黄绿控制与神奇最小化动画");
        float cWin = beginCard();
        addToggle(kCtrlTrafficLights, L"活动窗口左上角显示红/黄/绿三色标（自动隐藏右侧系统 - □ ×）");
        addToggle(kCtrlMinimizeAnim, L"窗口最小化启用 macOS「咻」一下神奇漏斗吸入动效 (Genie Effect)");
        endCard(cWin);

        addSection(L"1:1 macOS 无边框 3D 透视台前调度（Stage Manager）");
        float c0 = beginCard();
        addToggle(kCtrlStageEnabled, L"启用 3D 透视台前调度（壁纸悬浮侧倾预览 + 左下角应用徽标）");
        addToggle(kCtrlStageAutoHide, L"窗口靠近左边缘或最大化时自动收起左侧舞台");
        addSlider(kCtrlStageMaxGroups, L"最多显示组数", 3.0f, 7.0f, 1.0f);
        endCard(c0);

        addSection(L"以台前调度替代 Windows 原生 Alt+Tab 任务切换");
        float c1 = beginCard();
        addToggle(kCtrlReplaceAltTab, L"启用毛玻璃台前调度切换器替代原生 Alt+Tab");
        addSegments(kCtrlStageShortcut, {L"Alt+Tab", L"Ctrl+Alt+Tab", L"Alt+Q", L"Ctrl+Alt+S"});
        endCard(c1);

        addActionPair(kCtrlRestoreNativeAltTab, L"恢复 Windows 原生 Alt+Tab", false,
                      kCtrlOpenMissionControl, L"打开调度中心 (Mission Control)", true);

        float c2 = beginCard();
        y += 8.0f;
        m_infoLines.push_back({L"• 左上角红/黄/绿分别对应：关闭窗口、咻一下最小化入 Dock、最大化/还原", y, false});
        y += 22.0f;
        m_infoLines.push_back({L"• 关闭上述开关或退出 MacDock 时，所有窗口的原生标题栏按钮 100% 自动无损还原", y, true});
        y += 22.0f;
        m_infoLines.push_back({L"• 台前调度开启后自动将主舞台窗口向右轻推避让，Shift+点击可合并多窗口同台", y, true});
        y += 24.0f;
        endCard(c2);
    } else if (m_activeTab == 2) {
        // ---- Tab 2: 灵动岛、右上角通知与菜单栏 ----
        addSection(L"灵动岛（Dynamic Island：胶囊 / 刘海屏双模式 + 通知独占开关）");
        float cIsl = beginCard();
        addToggle(kCtrlIslandEnabled, L"启用顶部灵动岛（实时声波频谱、同步歌词与悬停音乐控台）");
        addSegments(kCtrlIslandStyle, {L"灵动胶囊模式 (Capsule)", L"MacBook 刘海屏模式 (Notch)"});
        addToggle(kCtrlIslandNotifs, L"系统通知仅从灵动岛弹出（开启后不再重复显示右上角通知横幅）");
        endCard(cIsl);

        addSection(L"系统通知接管与顶部 macOS 菜单栏");
        float c0 = beginCard();
        addToggle(kCtrlSuppressNativeToast, L"拦截隐藏 Windows 右下角原生通知，统一在顶部弹出");
        addToggle(kCtrlNotifBanners, L"右上角菜单栏弹出通知横幅（当关闭灵动岛通知独占时生效）");
        addToggle(kCtrlMenuBarEnabled, L"启用顶部毛玻璃菜单栏（白色后台运行图标 + 内嵌电量百分比电池）");
        addToggle(kCtrlMenuBarReserve, L"为顶部菜单栏预留 28px 工作区（防止最大化窗口遮挡）");
        endCard(c0);

        addActionPair(kCtrlOpenControlCenter, L"打开液态玻璃控制中心", true, kCtrlOpenNotifCenter,
                      L"打开 MacDock 通知中心", false);
        addActionPair(kCtrlOpenWifiSettings, L"打开 Wi-Fi 网络面板", false, kCtrlRestoreTaskbar,
                      L"临时切换 Windows 任务栏 (Ctrl+Alt+T)", false);

        float c2 = beginCard();
        y += 8.0f;
        m_infoLines.push_back({L"• 顶部菜单栏自动检测 WorkBuddy、KeyBuddy、微信等后台程序并以纯白图标展示", y, false});
        y += 22.0f;
        m_infoLines.push_back({L"• 点击电池内嵌百分比图标即可查看当前电源功率与预计充满所需时间", y, true});
        y += 24.0f;
        endCard(c2);
    } else if (m_activeTab == 3) {
        // ---- Tab 3: 9 款 macOS 桌面小组件 ----
        addSection(L"macOS 桌面小组件库（9 款实用组件 · 支持自由拖拽排版）");
        float c0 = beginCard();
        addToggle(kCtrlWidgetsEnabled, L"启用桌面毛玻璃小组件系统");
        addToggle(kCtrlWidgetClock, L"1. 时钟组件（仿真秒针表盘 + 数字时间日期）");
        addToggle(kCtrlWidgetWeather, L"2. 天气组件（实时气温、天气图标、湿度与温差）");
        addToggle(kCtrlWidgetCalendar, L"3. 月历组件（当月日历、今日高亮与翻月按钮）");
        addToggle(kCtrlWidgetSysmon, L"4. 系统监控组件（实时 CPU 与内存占用进度条）");
        addToggle(kCtrlWidgetNote, L"5. 快捷便签组件（直接点击桌面便签即可输入中英文与粘贴！）");
        addToggle(kCtrlWidgetBattery, L"6. 电池健康组件（电量圆环与预计充满所需时间）");
        addToggle(kCtrlWidgetMusic, L"7. 黑胶音乐歌词组件（专辑唱片、实时同步歌词与切歌）");
        addToggle(kCtrlWidgetPomodoro, L"8. 专注番茄钟组件（25:00 环形倒计时，点击开始/暂停/重置）");
        addToggle(kCtrlWidgetLaunchpad, L"9. 桌面启动台组件（快捷方式/文件夹，支持右侧折叠为小条）");
        endCard(c0);

        addSection(L"桌面启动台外观");
        float cLaunch = beginCard();
        addSlider(kCtrlLaunchpadOpacity, L"背景不透明度", 0.0f, 1.0f, 0.01f);
        endCard(cLaunch);

        addSection(L"天气组件城市定位");
        float c1 = beginCard();
        addSegments(kCtrlWeatherCity, {L"自动定位", L"北京", L"上海", L"深圳", L"广州"});
        endCard(c1);

        addActionPair(kCtrlRefreshWeather, L"立即刷新实时天气", true, kCtrlResetWidgets, L"重置默认小组件布局",
                      false);
    } else {
        // ---- Tab 4: 启动台、Spotlight 与全局快捷键 ----
        addSection(L"启动台（Launchpad）与 Spotlight 聚焦搜索快捷键");
        float cKey = beginCard();
        addToggle(kCtrlGlobalHotkeys, L"启用 macOS 全局快捷键总开关");
        addSegments(kCtrlLaunchpadShortcut,
                    {L"Alt+Space", L"Ctrl+Alt+L", L"Alt+A", L"Ctrl+Shift+Space", L"F4"});
        addSegments(kCtrlSpotlightShortcut, {L"Alt+Q (Spotlight)", L"Ctrl+Alt+F", L"Alt+S"});
        endCard(cKey);

        addActionPair(kCtrlOpenLaunchpad, L"打开启动台 (支持搜索/右键卸载)", true, kCtrlOpenSpotlight,
                      L"打开 Spotlight 搜索与计算器", false);

        addSection(L"热角与常规桌面行为");
        float c0 = beginCard();
        addToggle(kCtrlHotCorners, L"启用屏幕热角（左上角调度中心 / 右上角启动台）");
        addToggle(kCtrlFollowMonitor, L"多显示器下 Dock 随鼠标自动切换屏幕");
        addToggle(kCtrlHideFullscreen, L"全屏游戏 / 视频时自动隐藏 Dock");
        addToggle(kCtrlShowRecycle, L"Dock 右侧显示 macOS 银白金属网废纸篓");
        addToggle(kCtrlBounce, L"点击启动应用时启用弹性跳动动画");
        addToggle(kCtrlTooltip, L"悬停图标时显示毛玻璃名称气泡");
        addToggle(kCtrlAutoStart, L"随 Windows 开机自动启动 MacDock");
        endCard(c0);

        addActionPair(kCtrlOpenConfig, L"打开 config.json", false, kCtrlRestoreDefaults, L"恢复全部默认设置",
                      false);
    }

    m_maxScrollDip = std::max(0.0f, (y + 18.0f) - m_panelH);
    m_scrollDip = mathx::Clamp(m_scrollDip, 0.0f, m_maxScrollDip);
}

void SettingsWindow::CenterOnCurrentMonitor() {
    if (!m_hwnd) return;
    POINT pt{};
    GetCursorPos(&pt);
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);
    const int left = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - m_glass.WindowWidthPx()) / 2;
    const int top = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - m_glass.WindowHeightPx()) / 2;
    SetWindowPos(m_hwnd, HWND_NOTOPMOST, left, top, m_glass.WindowWidthPx(), m_glass.WindowHeightPx(),
                 SWP_SHOWWINDOW);
}

void SettingsWindow::Show(const DockConfig& config, const Theme& theme, float dpiScale, int initialTab) {
    if (!m_hwnd) return;
    if (IsIconic(m_hwnd)) {
        ShowWindow(m_hwnd, SW_RESTORE);
    }
    if (initialTab >= 0 && initialTab <= 4 && initialTab != m_activeTab) {
        m_activeTab = initialTab;
        m_scrollDip = 0.0f;
    }
    m_config = config;
    m_theme = theme;
    m_dpiScale = std::max(1.0f, dpiScale);
    m_autoStart = AutoStart::IsEnabled();
    m_hoverCtrl = -1;
    m_activeSliderCtrl = -1;

    BuildLayout();
    m_glass.ConfigureCard(m_panelW, m_panelH, m_shadowPad, 22.0f, m_dpiScale, m_theme, 32.0f,
                          m_theme.dark ? 0.44f : 0.58f);
    m_titleFmt =
        m_glass.CreateTextFormat(13.8f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_sectionFmt =
        m_glass.CreateTextFormat(11.4f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_labelFmt =
        m_glass.CreateTextFormat(12.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    m_valueFmt =
        m_glass.CreateTextFormat(11.8f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_TRAILING, false);
    m_centerFmt =
        m_glass.CreateTextFormat(11.4f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_CENTER, true);
    m_tabFmt =
        m_glass.CreateTextFormat(12.4f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);

    RedrawContent();

    if (!m_visible) {
        CenterOnCurrentMonitor();
    } else {
        SetWindowPos(m_hwnd, HWND_NOTOPMOST, 0, 0, m_glass.WindowWidthPx(), m_glass.WindowHeightPx(),
                     SWP_NOMOVE | SWP_SHOWWINDOW);
    }

    SetForegroundWindow(m_hwnd);
    m_visible = true;
}

void SettingsWindow::Minimize() {
    if (!m_hwnd || !m_visible) return;
    if (m_callbacks.onMinimizeSettings) {
        m_callbacks.onMinimizeSettings(m_hwnd);
    } else {
        ShowWindow(m_hwnd, SW_MINIMIZE);
    }
}

void SettingsWindow::Hide() {
    if (!m_visible) return;
    m_visible = false;
    m_activeSliderCtrl = -1;
    m_draggingWindow = false;
    if (GetCapture() == m_hwnd) ReleaseCapture();
    ShowWindow(m_hwnd, SW_HIDE);
    m_glass.ReleaseSurfaces();
}

void SettingsWindow::ApplyTheme(const Theme& theme) {
    m_theme = theme;
    if (!m_visible || !m_hwnd || IsIconic(m_hwnd)) return;
    m_glass.ApplyTheme(theme, theme.dark ? 0.44f : 0.58f);
    RedrawContent();
}

void SettingsWindow::SyncConfig(const DockConfig& config) {
    m_config = config;
    m_autoStart = AutoStart::IsEnabled();
    if (m_visible && !IsIconic(m_hwnd)) {
        BuildLayout();
        RedrawContent();
    }
}

float SettingsWindow::GetSliderValue(int id) const {
    switch (id) {
        case kCtrlIconSize: return m_config.iconSize;
        case kCtrlMagnification: return m_config.magnification;
        case kCtrlCornerRadius: return m_config.cornerRadius;
        case kCtrlBlurRadius: return m_config.blurRadius;
        case kCtrlGlassOpacity: return m_config.glassOpacity;
        case kCtrlStageMaxGroups: return static_cast<float>(m_config.stageManagerMaxGroups);
        case kCtrlLaunchpadOpacity: return m_config.launchpadOpacity;
        default: return 0.0f;
    }
}

void SettingsWindow::SetSliderValue(int id, float value, bool persist) {
    switch (id) {
        case kCtrlIconSize: m_config.iconSize = value; break;
        case kCtrlMagnification: m_config.magnification = value; break;
        case kCtrlCornerRadius: m_config.cornerRadius = value; break;
        case kCtrlBlurRadius: m_config.blurRadius = value; break;
        case kCtrlGlassOpacity: m_config.glassOpacity = value; break;
        case kCtrlStageMaxGroups: m_config.stageManagerMaxGroups = static_cast<int>(std::lround(value)); break;
        case kCtrlLaunchpadOpacity: m_config.launchpadOpacity = value; break;
        default: return;
    }
    if (m_callbacks.onConfigChanged) m_callbacks.onConfigChanged(m_config, persist);
}

std::wstring SettingsWindow::FormatSliderValue(int id, float value) const {
    wchar_t buf[32]{};
    switch (id) {
        case kCtrlIconSize:
        case kCtrlCornerRadius:
        case kCtrlBlurRadius:
            swprintf_s(buf, L"%.0f px", value);
            break;
        case kCtrlMagnification:
            swprintf_s(buf, L"%.2fx", value);
            break;
        case kCtrlGlassOpacity:
        case kCtrlLaunchpadOpacity:
            swprintf_s(buf, L"%.0f%%", value * 100.0f);
            break;
        case kCtrlStageMaxGroups:
            swprintf_s(buf, L"%.0f 组", value);
            break;
        default:
            break;
    }
    return buf;
}

bool SettingsWindow::IsWidgetTypeActive(const std::wstring& type) const {
    for (const auto& w : m_config.widgets) {
        if (w.type == type && w.enabled) return true;
    }
    return false;
}

void SettingsWindow::ToggleWidgetType(const std::wstring& type) {
    bool found = false;
    for (auto& w : m_config.widgets) {
        if (w.type == type) {
            w.enabled = !w.enabled;
            found = true;
            if (w.enabled) m_config.desktopWidgetsEnabled = true;
            break;
        }
    }
    if (!found) {
        WidgetConfig nw;
        nw.id = type + L"_1";
        nw.type = type;
        if (type == L"launchpad") {
            nw.x = 36.0f;
            nw.y = 600.0f;
        } else {
            nw.x = 36.0f + static_cast<float>(m_config.widgets.size() % 3) * 268.0f;
            nw.y = 56.0f + static_cast<float>(m_config.widgets.size() / 3) * 172.0f;
        }
        nw.enabled = true;
        m_config.widgets.push_back(std::move(nw));
        m_config.desktopWidgetsEnabled = true;
    }
}

bool SettingsWindow::GetToggleValue(int id) const {
    switch (id) {
        case kCtrlFollowMonitor: return m_config.followMouseMonitor;
        case kCtrlSmartHide: return m_config.smartHide;
        case kCtrlHideFullscreen: return m_config.hideOnFullscreen;
        case kCtrlShowUnpinned: return m_config.showRunningUnpinned;
        case kCtrlShowDownloads: return m_config.showDownloadsStack;
        case kCtrlShowRecycle: return m_config.showRecycleBin;
        case kCtrlWindowPreview: return m_config.enableWindowPreview;
        case kCtrlMinimizeAnim: return m_config.enableMinimizeAnim;
        case kCtrlBounce: return m_config.enableBounce;
        case kCtrlTooltip: return m_config.enableTooltip;
        case kCtrlUseMacIcons: return m_config.useMacSystemIcons;
        case kCtrlTrafficLights: return m_config.macWindowTrafficLights;
        case kCtrlStageEnabled: return m_config.stageManagerEnabled;
        case kCtrlStageAutoHide: return m_config.stageManagerAutoHide;
        case kCtrlReplaceAltTab: return m_config.replaceAltTabWithStage;
        case kCtrlIslandEnabled: return m_config.dynamicIslandEnabled;
        case kCtrlIslandNotifs: return m_config.islandNotifications;
        case kCtrlSuppressNativeToast: return m_config.suppressNativeToast;
        case kCtrlMenuBarEnabled: return m_config.menuBarEnabled;
        case kCtrlMenuBarReserve: return m_config.menuBarReserveTop;
        case kCtrlNotifBanners: return m_config.showNotificationBanners;
        case kCtrlShowLaunchpad: return m_config.showLaunchpadIcon;
        case kCtrlShowDockMusic: return m_config.showDockMusic;
        case kCtrlShowDockTray: return m_config.showDockTray;
        case kCtrlShowDockPower: return m_config.showDockPower;
        case kCtrlWidgetsEnabled: return m_config.desktopWidgetsEnabled;
        case kCtrlWidgetClock: return IsWidgetTypeActive(L"clock");
        case kCtrlWidgetWeather: return IsWidgetTypeActive(L"weather");
        case kCtrlWidgetCalendar: return IsWidgetTypeActive(L"calendar");
        case kCtrlWidgetSysmon: return IsWidgetTypeActive(L"sysmon");
        case kCtrlWidgetNote: return IsWidgetTypeActive(L"note");
        case kCtrlWidgetBattery: return IsWidgetTypeActive(L"battery");
        case kCtrlWidgetMusic: return IsWidgetTypeActive(L"music");
        case kCtrlWidgetPomodoro: return IsWidgetTypeActive(L"pomodoro");
        case kCtrlWidgetLaunchpad: return IsWidgetTypeActive(L"launchpad");
        case kCtrlGlobalHotkeys: return m_config.enableGlobalHotkeys;
        case kCtrlHotCorners: return m_config.enableHotCorners;
        case kCtrlAutoStart: return m_autoStart;
        default: return false;
    }
}

void SettingsWindow::ToggleItem(int id) {
    if (id == kCtrlAutoStart) {
        const bool next = !m_autoStart;
        if (AutoStart::SetEnabled(next)) m_autoStart = next;
        RedrawContent();
        return;
    }
    switch (id) {
        case kCtrlFollowMonitor: m_config.followMouseMonitor = !m_config.followMouseMonitor; break;
        case kCtrlSmartHide: m_config.smartHide = !m_config.smartHide; break;
        case kCtrlHideFullscreen: m_config.hideOnFullscreen = !m_config.hideOnFullscreen; break;
        case kCtrlShowUnpinned: m_config.showRunningUnpinned = !m_config.showRunningUnpinned; break;
        case kCtrlShowDownloads: {
            const bool next = !(m_config.showDownloadsStack && m_config.showRunningUnpinned);
            m_config.showDownloadsStack = next;
            m_config.showRunningUnpinned = next;
            break;
        }
        case kCtrlShowRecycle: m_config.showRecycleBin = !m_config.showRecycleBin; break;
        case kCtrlWindowPreview: m_config.enableWindowPreview = !m_config.enableWindowPreview; break;
        case kCtrlMinimizeAnim: m_config.enableMinimizeAnim = !m_config.enableMinimizeAnim; break;
        case kCtrlBounce: m_config.enableBounce = !m_config.enableBounce; break;
        case kCtrlTooltip: m_config.enableTooltip = !m_config.enableTooltip; break;
        case kCtrlUseMacIcons: m_config.useMacSystemIcons = !m_config.useMacSystemIcons; break;
        case kCtrlTrafficLights: m_config.macWindowTrafficLights = !m_config.macWindowTrafficLights; break;
        case kCtrlStageEnabled: m_config.stageManagerEnabled = !m_config.stageManagerEnabled; break;
        case kCtrlStageAutoHide: m_config.stageManagerAutoHide = !m_config.stageManagerAutoHide; break;
        case kCtrlReplaceAltTab: m_config.replaceAltTabWithStage = !m_config.replaceAltTabWithStage; break;
        case kCtrlIslandEnabled: m_config.dynamicIslandEnabled = !m_config.dynamicIslandEnabled; break;
        case kCtrlIslandNotifs: m_config.islandNotifications = !m_config.islandNotifications; break;
        case kCtrlSuppressNativeToast: m_config.suppressNativeToast = !m_config.suppressNativeToast; break;
        case kCtrlMenuBarEnabled: m_config.menuBarEnabled = !m_config.menuBarEnabled; break;
        case kCtrlMenuBarReserve: m_config.menuBarReserveTop = !m_config.menuBarReserveTop; break;
        case kCtrlNotifBanners: m_config.showNotificationBanners = !m_config.showNotificationBanners; break;
        case kCtrlShowLaunchpad: m_config.showLaunchpadIcon = !m_config.showLaunchpadIcon; break;
        case kCtrlShowDockMusic: m_config.showDockMusic = !m_config.showDockMusic; break;
        case kCtrlShowDockTray: m_config.showDockTray = !m_config.showDockTray; break;
        case kCtrlShowDockPower: m_config.showDockPower = !m_config.showDockPower; break;
        case kCtrlWidgetsEnabled: m_config.desktopWidgetsEnabled = !m_config.desktopWidgetsEnabled; break;
        case kCtrlWidgetClock: ToggleWidgetType(L"clock"); break;
        case kCtrlWidgetWeather: ToggleWidgetType(L"weather"); break;
        case kCtrlWidgetCalendar: ToggleWidgetType(L"calendar"); break;
        case kCtrlWidgetSysmon: ToggleWidgetType(L"sysmon"); break;
        case kCtrlWidgetNote: ToggleWidgetType(L"note"); break;
        case kCtrlWidgetBattery: ToggleWidgetType(L"battery"); break;
        case kCtrlWidgetMusic: ToggleWidgetType(L"music"); break;
        case kCtrlWidgetPomodoro: ToggleWidgetType(L"pomodoro"); break;
        case kCtrlWidgetLaunchpad: ToggleWidgetType(L"launchpad"); break;
        case kCtrlGlobalHotkeys: m_config.enableGlobalHotkeys = !m_config.enableGlobalHotkeys; break;
        case kCtrlHotCorners: m_config.enableHotCorners = !m_config.enableHotCorners; break;
        default: return;
    }
    if (m_callbacks.onConfigChanged) m_callbacks.onConfigChanged(m_config, true);
    RedrawContent();
}

int SettingsWindow::GetSegmentSelected(int id) const {
    if (id == kCtrlDockTheme) {
        if (m_config.dockTheme == L"obsidian_noir") return 1;
        if (m_config.dockTheme == L"pearl_frost") return 2;
        if (m_config.dockTheme == L"aurora_neon") return 3;
        if (m_config.dockTheme == L"minimal_float") return 4;
        return 0;
    }
    if (id == kCtrlIndicatorStyle) {
        if (m_config.indicatorStyle == L"pill") return 1;
        if (m_config.indicatorStyle == L"none") return 2;
        return 0;
    }
    if (id == kCtrlIslandStyle) {
        return (m_config.islandStyle == L"notch") ? 1 : 0;
    }
    if (id == kCtrlLaunchpadShortcut) {
        if (m_config.launchpadHotkey == L"ctrl+alt+l") return 1;
        if (m_config.launchpadHotkey == L"alt+a") return 2;
        if (m_config.launchpadHotkey == L"ctrl+shift+space") return 3;
        if (m_config.launchpadHotkey == L"f4") return 4;
        return 0;
    }
    if (id == kCtrlSpotlightShortcut) {
        if (m_config.spotlightHotkey == L"ctrl+alt+f") return 1;
        if (m_config.spotlightHotkey == L"alt+s") return 2;
        return 0;
    }
    if (id == kCtrlDockPosition) {
        if (m_config.dockPosition == L"left") return 1;
        if (m_config.dockPosition == L"right") return 2;
        return 0;
    }
    if (id == kCtrlTaskbarMode) {
        if (m_config.taskbarMode == L"appbar") return 1;
        if (m_config.taskbarMode == L"hide") return 2;
        return 0;
    }
    if (id == kCtrlStageShortcut) {
        if (m_config.stageSwitcherHotkey == L"ctrl+alt+tab") return 1;
        if (m_config.stageSwitcherHotkey == L"alt+q") return 2;
        if (m_config.stageSwitcherHotkey == L"ctrl+alt+s") return 3;
        return 0;
    }
    if (id == kCtrlWeatherCity) {
        if (m_config.weatherCity == L"Beijing") return 1;
        if (m_config.weatherCity == L"Shanghai") return 2;
        if (m_config.weatherCity == L"Shenzhen") return 3;
        if (m_config.weatherCity == L"Guangzhou") return 4;
        return 0;
    }
    return 0;
}

void SettingsWindow::SelectSegment(int id, int segIndex) {
    if (id == kCtrlDockTheme) {
        static const wchar_t* kThemes[] = {L"sequoia_glass", L"obsidian_noir", L"pearl_frost", L"aurora_neon",
                                           L"minimal_float"};
        m_config.dockTheme = kThemes[std::clamp(segIndex, 0, 4)];
    } else if (id == kCtrlIndicatorStyle) {
        static const wchar_t* kInds[] = {L"dot", L"pill", L"none"};
        m_config.indicatorStyle = kInds[std::clamp(segIndex, 0, 2)];
    } else if (id == kCtrlIslandStyle) {
        m_config.islandStyle = (segIndex == 1) ? L"notch" : L"capsule";
    } else if (id == kCtrlLaunchpadShortcut) {
        static const wchar_t* kLp[] = {L"alt+space", L"ctrl+alt+l", L"alt+a", L"ctrl+shift+space", L"f4"};
        m_config.launchpadHotkey = kLp[std::clamp(segIndex, 0, 4)];
    } else if (id == kCtrlSpotlightShortcut) {
        static const wchar_t* kSp[] = {L"alt+q", L"ctrl+alt+f", L"alt+s"};
        m_config.spotlightHotkey = kSp[std::clamp(segIndex, 0, 2)];
    } else if (id == kCtrlDockPosition) {
        m_config.dockPosition = (segIndex == 1) ? L"left" : (segIndex == 2 ? L"right" : L"bottom");
    } else if (id == kCtrlTaskbarMode) {
        m_config.taskbarMode = (segIndex == 1) ? L"appbar" : (segIndex == 2 ? L"hide" : L"keep");
    } else if (id == kCtrlStageShortcut) {
        static const wchar_t* kKeys[] = {L"alt+tab", L"ctrl+alt+tab", L"alt+q", L"ctrl+alt+s"};
        m_config.stageSwitcherHotkey = kKeys[std::clamp(segIndex, 0, 3)];
    } else if (id == kCtrlWeatherCity) {
        static const wchar_t* kCities[] = {L"", L"Beijing", L"Shanghai", L"Shenzhen", L"Guangzhou"};
        m_config.weatherCity = kCities[std::clamp(segIndex, 0, 4)];
    } else {
        return;
    }
    if (m_callbacks.onConfigChanged) m_callbacks.onConfigChanged(m_config, true);
    if (id == kCtrlWeatherCity && m_callbacks.onRefreshWeather) m_callbacks.onRefreshWeather();
    RedrawContent();
}

void SettingsWindow::UpdateSliderFromDipX(int controlIdx, float dipX, bool persist) {
    if (controlIdx < 0 || static_cast<size_t>(controlIdx) >= m_controls.size()) return;
    const auto& c = m_controls[controlIdx];
    const float ratio =
        mathx::Clamp((dipX - c.interactiveRect.x) / std::max(1.0f, c.interactiveRect.w), 0.0f, 1.0f);
    float val = c.minVal + ratio * (c.maxVal - c.minVal);
    if (c.step > 0.0f) val = std::round(val / c.step) * c.step;
    val = mathx::Clamp(val, c.minVal, c.maxVal);
    SetSliderValue(c.id, val, persist);
    RedrawContent();
}

int SettingsWindow::HitTestControl(float dipX, float dipY) const {
    const float lx = dipX - m_shadowPad;
    const float ly = dipY - m_shadowPad;
    if (lx < 0.0f || ly < 0.0f || lx > m_panelW || ly > m_panelH) return -1;

    for (size_t i = 0; i < m_controls.size(); ++i) {
        const auto& c = m_controls[i];
        const float testY = c.fixedSidebar ? ly : (ly + m_scrollDip);
        if (!c.fixedSidebar && (ly < 8.0f || ly > m_panelH - 8.0f)) continue;
        const RectF& hitRect = (c.kind == ControlKind::Toggle) ? c.rect : c.interactiveRect;
        if (hitRect.Contains(lx, testY)) return static_cast<int>(i);
    }
    return -1;
}

void SettingsWindow::RedrawContent() {
    const float s = m_dpiScale;
    const float wPx = m_glass.CardWidthPx();
    const float hPx = m_glass.CardHeightPx();
    const float rPx = std::round(22.0f * s);
    const float line = std::max(1.0f, std::round(1.0f * s));
    const float sidePx = m_sidebarW * s;

    m_glass.DrawForeground([&](ID2D1DeviceContext* ctx) {
        ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

        winrt::com_ptr<ID2D1SolidColorBrush> outerB, innerB, sideBg, sepB, cardBg, textB, secB, accentB,
            whiteB, trackB, redB, yellowB, greenB, symB, btnBg, btnHover;
        ctx->CreateSolidColorBrush(m_theme.outerBorder.ToD2D(), outerB.put());
        ctx->CreateSolidColorBrush(m_theme.innerTop.ToD2D(), innerB.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(0, 0, 0, 0.22f) : D2D1::ColorF(0, 0, 0, 0.045f), sideBg.put());
        ctx->CreateSolidColorBrush(m_theme.separator.ToD2D(), sepB.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.065f) : D2D1::ColorF(0, 0, 0, 0.045f), cardBg.put());
        ctx->CreateSolidColorBrush(m_theme.tooltipText.ToD2D(), textB.put());
        D2D1_COLOR_F sc = m_theme.tooltipText.ToD2D();
        sc.a *= 0.62f;
        ctx->CreateSolidColorBrush(sc, secB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.94f), accentB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), whiteB.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.20f) : D2D1::ColorF(0, 0, 0, 0.16f), trackB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 95 / 255.0f, 86 / 255.0f, 1.0f), redB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 189 / 255.0f, 46 / 255.0f, 1.0f), yellowB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(39 / 255.0f, 201 / 255.0f, 63 / 255.0f, 1.0f), greenB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(0.14f, 0.08f, 0.04f, 0.86f), symB.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.10f) : D2D1::ColorF(0, 0, 0, 0.06f), btnBg.put());
        ctx->CreateSolidColorBrush(
            m_theme.dark ? D2D1::ColorF(1, 1, 1, 0.18f) : D2D1::ColorF(0, 0, 0, 0.11f), btnHover.put());

        ctx->FillRectangle(D2D1::RectF(0.0f, 0.0f, sidePx, hPx), sideBg.get());
        ctx->DrawLine(D2D1::Point2F(sidePx, 0.0f), D2D1::Point2F(sidePx, hPx), sepB.get(), line);

        if (m_titleFmt) {
            const wchar_t* brand = L"MacDock v3.2";
            ctx->DrawTextW(brand, static_cast<UINT32>(wcslen(brand)), m_titleFmt.get(),
                           D2D1::RectF(80.0f * s, 10.0f * s, (m_sidebarW - 6.0f) * s, 34.0f * s),
                           textB.get());
        }
        if (m_sectionFmt) {
            const wchar_t* dev = L"开发者：爱运动的Cc";
            ctx->DrawTextW(dev, static_cast<UINT32>(wcslen(dev)), m_sectionFmt.get(),
                           D2D1::RectF(16.0f * s, (m_panelH - 36.0f) * s, (m_sidebarW - 12.0f) * s,
                                       (m_panelH - 12.0f) * s),
                           secB.get());
        }

        // 先绘制左侧栏固定按钮（三色交通灯 + 分栏标签）
        for (size_t i = 0; i < m_controls.size(); ++i) {
            const auto& c = m_controls[i];
            if (!c.fixedSidebar) continue;
            const bool hov = (static_cast<int>(i) == m_hoverCtrl);

            if (c.kind == ControlKind::TrafficBtn) {
                const float cx = (c.rect.x + c.rect.w * 0.5f) * s;
                const float cy = (c.rect.y + c.rect.h * 0.5f) * s;
                const float rad = 6.2f * s;
                ID2D1SolidColorBrush* fill =
                    (c.segmentIndex == 0) ? redB.get() : (c.segmentIndex == 1 ? yellowB.get() : greenB.get());
                ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad, rad), fill);
                if (m_hoverTrafficGroup || hov) {
                    if (c.segmentIndex == 0) {
                        const float d = 2.6f * s;
                        ctx->DrawLine(D2D1::Point2F(cx - d, cy - d), D2D1::Point2F(cx + d, cy + d), symB.get(),
                                      1.3f * s);
                        ctx->DrawLine(D2D1::Point2F(cx + d, cy - d), D2D1::Point2F(cx - d, cy + d), symB.get(),
                                      1.3f * s);
                    } else if (c.segmentIndex == 1) {
                        ctx->DrawLine(D2D1::Point2F(cx - 3.3f * s, cy), D2D1::Point2F(cx + 3.3f * s, cy),
                                      symB.get(), 1.4f * s);
                    } else {
                        ctx->DrawLine(D2D1::Point2F(cx - 3.0f * s, cy), D2D1::Point2F(cx + 3.0f * s, cy),
                                      symB.get(), 1.3f * s);
                        ctx->DrawLine(D2D1::Point2F(cx, cy - 3.0f * s), D2D1::Point2F(cx, cy + 3.0f * s),
                                      symB.get(), 1.3f * s);
                    }
                }
            } else if (c.kind == ControlKind::TabBtn) {
                const bool active = ((c.id - kCtrlTabBase) == m_activeTab);
                const D2D1_RECT_F tr = D2D1::RectF(c.rect.x * s, c.rect.y * s, (c.rect.x + c.rect.w) * s,
                                                   (c.rect.y + c.rect.h) * s);
                if (active || hov) {
                    ctx->FillRoundedRectangle(D2D1::RoundedRect(tr, 8.0f * s, 8.0f * s),
                                              active ? accentB.get() : btnHover.get());
                }
                if (m_tabFmt) {
                    ctx->DrawTextW(c.label.c_str(), static_cast<UINT32>(c.label.size()), m_tabFmt.get(),
                                   D2D1::RectF((c.rect.x + 12.0f) * s, c.rect.y * s,
                                               (c.rect.x + c.rect.w - 6.0f) * s, (c.rect.y + c.rect.h) * s),
                                   active ? whiteB.get() : textB.get());
                }
            }
        }

        // 右侧可滚动内容区裁剪绘制
        ctx->PushAxisAlignedClip(D2D1::RectF(sidePx + line, 6.0f * s, wPx - 4.0f * s, hPx - 6.0f * s),
                                 D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        const float yOff = -m_scrollDip;

        for (const auto& rc : m_cardRects) {
            LiquidGlass::DrawGlassCard(
                ctx,
                D2D1::RectF(rc.x * s, (rc.y + yOff) * s, (rc.x + rc.w) * s, (rc.y + rc.h + yOff) * s),
                14.0f * s, false, m_theme.dark, s);
        }

        for (const auto& [title, yDip] : m_sectionHeaders) {
            if (m_sectionFmt) {
                ctx->DrawTextW(title.c_str(), static_cast<UINT32>(title.size()), m_sectionFmt.get(),
                               D2D1::RectF((m_sidebarW + 24.0f) * s, (yDip + yOff) * s, (m_panelW - 20.0f) * s,
                                           (yDip + 18.0f + yOff) * s),
                               secB.get());
            }
        }

        for (const auto& info : m_infoLines) {
            if (m_labelFmt) {
                ctx->DrawTextW(info.text.c_str(), static_cast<UINT32>(info.text.size()), m_labelFmt.get(),
                               D2D1::RectF((m_sidebarW + 28.0f) * s, (info.yDip + yOff) * s,
                                           (m_panelW - 26.0f) * s, (info.yDip + 20.0f + yOff) * s),
                               info.dim ? secB.get() : textB.get());
            }
        }

        for (size_t i = 0; i < m_controls.size(); ++i) {
            const auto& c = m_controls[i];
            if (c.fixedSidebar) continue;
            const bool hov = (static_cast<int>(i) == m_hoverCtrl);

            if (c.kind == ControlKind::Slider) {
                const float val = GetSliderValue(c.id);
                const float ratio =
                    mathx::Clamp((val - c.minVal) / std::max(0.0001f, c.maxVal - c.minVal), 0.0f, 1.0f);
                if (m_labelFmt) {
                    ctx->DrawTextW(c.label.c_str(), static_cast<UINT32>(c.label.size()), m_labelFmt.get(),
                                   D2D1::RectF((c.rect.x + 14.0f) * s, (c.rect.y + yOff) * s,
                                               (c.interactiveRect.x - 6.0f) * s,
                                               (c.rect.y + c.rect.h + yOff) * s),
                                   textB.get());
                }
                const float tx0 = c.interactiveRect.x * s;
                const float tx1 = (c.interactiveRect.x + c.interactiveRect.w) * s;
                const float ty2 = (c.rect.y + c.rect.h * 0.5f + yOff) * s;
                const float th = 4.0f * s;
                const float knobX = tx0 + (tx1 - tx0) * ratio;
                ctx->FillRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(tx0, ty2 - th * 0.5f, tx1, ty2 + th * 0.5f), th * 0.5f,
                                      th * 0.5f),
                    trackB.get());
                ctx->FillRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(tx0, ty2 - th * 0.5f, knobX, ty2 + th * 0.5f), th * 0.5f,
                                      th * 0.5f),
                    accentB.get());
                const float kr = (hov || static_cast<int>(i) == m_activeSliderCtrl) ? 8.0f * s : 7.0f * s;
                ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(knobX, ty2), kr, kr), whiteB.get());
                ctx->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(knobX, ty2), kr, kr), outerB.get(), 0.8f * s);
                if (m_valueFmt) {
                    const std::wstring vtxt = FormatSliderValue(c.id, val);
                    ctx->DrawTextW(vtxt.c_str(), static_cast<UINT32>(vtxt.size()), m_valueFmt.get(),
                                   D2D1::RectF(tx1 + 4.0f * s, (c.rect.y + yOff) * s,
                                               (c.rect.x + c.rect.w - 12.0f) * s,
                                               (c.rect.y + c.rect.h + yOff) * s),
                                   secB.get());
                }
            } else if (c.kind == ControlKind::Toggle) {
                const bool on = GetToggleValue(c.id);
                if (m_labelFmt) {
                    ctx->DrawTextW(c.label.c_str(), static_cast<UINT32>(c.label.size()), m_labelFmt.get(),
                                   D2D1::RectF((c.rect.x + 14.0f) * s, (c.rect.y + yOff) * s,
                                               (c.interactiveRect.x - 10.0f) * s,
                                               (c.rect.y + c.rect.h + yOff) * s),
                                   textB.get());
                }
                const float sx = c.interactiveRect.x * s;
                const float sy = (c.interactiveRect.y + yOff) * s;
                const float sw = c.interactiveRect.w * s;
                const float sh = c.interactiveRect.h * s;
                ctx->FillRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(sx, sy, sx + sw, sy + sh), sh * 0.5f, sh * 0.5f),
                    on ? accentB.get() : trackB.get());
                const float pad = 2.0f * s;
                const float kr = (sh - pad * 2.0f) * 0.5f;
                const float kx = on ? (sx + sw - pad - kr) : (sx + pad + kr);
                ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, sy + sh * 0.5f), kr, kr), whiteB.get());
            } else if (c.kind == ControlKind::Segment) {
                const bool sel = (GetSegmentSelected(c.id) == c.segmentIndex);
                const D2D1_RECT_F sr =
                    D2D1::RectF((c.rect.x + 2.0f) * s, (c.rect.y + yOff) * s, (c.rect.x + c.rect.w - 2.0f) * s,
                                (c.rect.y + c.rect.h + yOff) * s);
                if (sel || hov) {
                    LiquidGlass::DrawGlassPill(ctx, sr, 9.0f * s, hov, sel,
                                               D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.96f),
                                               m_theme.dark, s);
                }
                if (m_centerFmt) {
                    ctx->DrawTextW(c.label.c_str(), static_cast<UINT32>(c.label.size()), m_centerFmt.get(), sr,
                                   sel ? whiteB.get() : textB.get());
                }
            } else if (c.kind == ControlKind::ActionBtn) {
                const D2D1_RECT_F br =
                    D2D1::RectF(c.rect.x * s, (c.rect.y + yOff) * s, (c.rect.x + c.rect.w) * s,
                                (c.rect.y + c.rect.h + yOff) * s);
                LiquidGlass::DrawGlassPill(ctx, br, 10.0f * s, hov, c.primary,
                                           D2D1::ColorF(10 / 255.0f, 132 / 255.0f, 1.0f, 0.96f),
                                           m_theme.dark, s);
                if (m_centerFmt) {
                    ctx->DrawTextW(c.label.c_str(), static_cast<UINT32>(c.label.size()), m_centerFmt.get(), br,
                                   c.primary ? whiteB.get() : textB.get());
                }
            }
        }

        // 右侧极细滚动条指示器
        if (m_maxScrollDip > 2.0f) {
            const float trackTop = 14.0f * s;
            const float trackH = hPx - 28.0f * s;
            const float thumbRatio = m_panelH / (m_panelH + m_maxScrollDip);
            const float thumbH = std::max(36.0f * s, trackH * thumbRatio);
            const float thumbY =
                trackTop + (trackH - thumbH) * mathx::Clamp(m_scrollDip / m_maxScrollDip, 0.0f, 1.0f);
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(wPx - 8.5f * s, thumbY, wPx - 4.5f * s, thumbY + thumbH),
                                  2.0f * s, 2.0f * s),
                trackB.get());
        }

        ctx->PopAxisAlignedClip();

        // 最外层 iOS 26 液态玻璃菲涅耳折射光边（彻底无生硬黑线框！）
        LiquidGlass::DrawGlassShell(ctx, D2D1::RectF(0.0f, 0.0f, wPx, hPx), rPx, m_theme.dark, s);
    });
}

LRESULT CALLBACK SettingsWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    SettingsWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<SettingsWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<SettingsWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleMessage(hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT SettingsWindow::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_SIZE:
            if (wParam == SIZE_RESTORED && m_visible) {
                RedrawContent();
            }
            break;

        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) {
                Hide();
                return 0;
            }
            break;

        case WM_MOUSEWHEEL: {
            if (m_maxScrollDip > 0.5f) {
                const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
                m_scrollDip = mathx::Clamp(m_scrollDip - static_cast<float>(delta) * 0.42f, 0.0f, m_maxScrollDip);
                RedrawContent();
            }
            return 0;
        }

        case WM_MOUSEMOVE: {
            const float dipX = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale;
            const float dipY = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale;
            if (m_draggingWindow) {
                POINT pt{};
                GetCursorPos(&pt);
                SetWindowPos(hwnd, HWND_NOTOPMOST, pt.x - m_dragWindowOffset.x, pt.y - m_dragWindowOffset.y,
                             0, 0, SWP_NOSIZE);
                return 0;
            }
            if (m_activeSliderCtrl >= 0) {
                UpdateSliderFromDipX(m_activeSliderCtrl, dipX - m_shadowPad, false);
                return 0;
            }
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            const float lx = dipX - m_shadowPad;
            const float ly = dipY - m_shadowPad;
            const bool inTraffic = (lx >= 8.0f && lx <= 76.0f && ly >= 8.0f && ly <= 34.0f);
            const int hit = HitTestControl(dipX, dipY);
            if (hit != m_hoverCtrl || inTraffic != m_hoverTrafficGroup) {
                m_hoverCtrl = hit;
                m_hoverTrafficGroup = inTraffic;
                RedrawContent();
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            if (m_hoverCtrl != -1 || m_hoverTrafficGroup) {
                m_hoverCtrl = -1;
                m_hoverTrafficGroup = false;
                RedrawContent();
            }
            return 0;

        case WM_LBUTTONDOWN: {
            const float dipX = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale;
            const float dipY = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale;
            const int hit = HitTestControl(dipX, dipY);
            if (hit >= 0 && m_controls[hit].kind == ControlKind::Slider) {
                m_activeSliderCtrl = hit;
                SetCapture(hwnd);
                UpdateSliderFromDipX(hit, dipX - m_shadowPad, false);
                return 0;
            }
            // 允许按住顶部栏或左侧栏空白处自由拖拽窗口
            const float lx = dipX - m_shadowPad;
            if (hit < 0 && dipY >= m_shadowPad && (dipY <= m_shadowPad + 44.0f || lx <= m_sidebarW)) {
                m_draggingWindow = true;
                SetCapture(hwnd);
                POINT pt{};
                GetCursorPos(&pt);
                RECT wr{};
                GetWindowRect(hwnd, &wr);
                m_dragWindowOffset = {pt.x - wr.left, pt.y - wr.top};
                return 0;
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            const float dipX = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale;
            const float dipY = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale;
            if (m_draggingWindow) {
                m_draggingWindow = false;
                if (GetCapture() == hwnd) ReleaseCapture();
                return 0;
            }
            if (m_activeSliderCtrl >= 0) {
                const int sliderIdx = m_activeSliderCtrl;
                m_activeSliderCtrl = -1;
                if (GetCapture() == hwnd) ReleaseCapture();
                UpdateSliderFromDipX(sliderIdx, dipX - m_shadowPad, true);
                return 0;
            }

            const int hit = HitTestControl(dipX, dipY);
            if (hit < 0) return 0;
            const auto& c = m_controls[hit];
            if (c.kind == ControlKind::TrafficBtn) {
                if (c.id == kCtrlClose) Hide();
                else if (c.id == kCtrlMinimize) Minimize();
                else if (c.id == kCtrlZoomCenter) CenterOnCurrentMonitor();
            } else if (c.kind == ControlKind::TabBtn) {
                m_activeTab = c.id - kCtrlTabBase;
                m_scrollDip = 0.0f;
                m_hoverCtrl = -1;
                BuildLayout();
                RedrawContent();
            } else if (c.kind == ControlKind::Toggle) {
                ToggleItem(c.id);
            } else if (c.kind == ControlKind::Segment) {
                SelectSegment(c.id, c.segmentIndex);
            } else if (c.kind == ControlKind::ActionBtn) {
                switch (c.id) {
                    case kCtrlOpenControlCenter:
                        if (m_callbacks.onOpenControlCenter) m_callbacks.onOpenControlCenter();
                        break;
                    case kCtrlOpenNotifCenter:
                        if (m_callbacks.onOpenNotificationCenter) m_callbacks.onOpenNotificationCenter();
                        break;
                    case kCtrlOpenWifiSettings:
                        Launcher::LaunchAsync(L"ms-settings:network-wifi");
                        break;
                    case kCtrlOpenLaunchpad:
                        if (m_callbacks.onOpenLaunchpad) m_callbacks.onOpenLaunchpad();
                        break;
                    case kCtrlOpenSpotlight:
                        if (m_callbacks.onOpenSpotlight) m_callbacks.onOpenSpotlight();
                        break;
                    case kCtrlOpenMissionControl:
                        if (m_callbacks.onOpenMissionControl) m_callbacks.onOpenMissionControl();
                        break;
                    case kCtrlOpenConfig:
                        if (m_callbacks.onOpenConfigFile) m_callbacks.onOpenConfigFile();
                        break;
                    case kCtrlRestoreDefaults:
                        if (m_callbacks.onRestoreDefaults) m_callbacks.onRestoreDefaults();
                        break;
                    case kCtrlRestoreTaskbar:
                        if (m_callbacks.onRestoreSystemTaskbar) m_callbacks.onRestoreSystemTaskbar();
                        break;
                    case kCtrlRestoreNativeAltTab:
                        m_config.replaceAltTabWithStage = false;
                        m_config.stageSwitcherHotkey = L"alt+tab";
                        if (m_callbacks.onConfigChanged) m_callbacks.onConfigChanged(m_config, true);
                        RedrawContent();
                        break;
                    case kCtrlResetWidgets:
                        m_config.widgets = DockConfig::DefaultWidgets();
                        m_config.desktopWidgetsEnabled = true;
                        m_config.launchpadOpacity = 1.0f;
                        if (m_callbacks.onConfigChanged) m_callbacks.onConfigChanged(m_config, true);
                        BuildLayout();
                        RedrawContent();
                        break;
                    case kCtrlRefreshWeather:
                        if (m_callbacks.onRefreshWeather) m_callbacks.onRefreshWeather();
                        break;
                    case kCtrlAddDockItem:
                        if (m_callbacks.onAddDockItem) m_callbacks.onAddDockItem();
                        break;
                    case kCtrlChooseMusicApp:
                        if (m_callbacks.onChooseMusicApp) m_callbacks.onChooseMusicApp();
                        break;
                    case kCtrlResetMusicApp:
                        if (m_callbacks.onResetMusicApp) m_callbacks.onResetMusicApp();
                        break;
                }
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
