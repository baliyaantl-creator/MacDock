#pragma once

#include <string>
#include <unordered_map>
#include <vector>

struct DockItemConfig {
    std::wstring name;
    std::wstring target;      // .exe / .lnk / shell:AppsFolder\... / 文件夹 / ms-settings: 等
    std::wstring args;
    std::wstring customIcon;  // 可选自定义 .png / .ico 图标路径
};

struct WidgetConfig {
    std::wstring id;          // 唯一标识（如 "clock_1", "weather_1", "calendar_1", "sysmon_1", "note_1", "battery_1", "music_1", "pomodoro_1"）
    std::wstring type;        // "clock" | "weather" | "calendar" | "sysmon" | "note" | "battery" | "music" | "pomodoro" | "launchpad"
    float x = 40.0f;          // 桌面坐标 X（DIP）
    float y = 56.0f;          // 桌面坐标 Y（DIP）
    bool enabled = true;
    bool collapsed = false;   // 抽屉折叠状态（当前用于桌面启动台）
};

struct DockConfig {
    int configVersion = 4;

    // ---- Dock 外观、美化主题与缩放 ----
    float iconSize = 48.0f;           // 基础图标尺寸（DIP）
    float magnification = 1.65f;      // 鱼眼最大放大倍率（1.0 ~ 2.4）
    float sigmaIcons = 1.45f;         // 高斯影响半径（单位：图标槽位）
    float iconSpacing = 8.0f;         // 图标间距（DIP）
    float paddingX = 12.0f;           // 底托左右内边距（DIP）
    float paddingY = 7.0f;            // 底托上下内边距（DIP）
    float bottomMargin = 10.0f;       // 距屏幕边缘距离（DIP）
    float cornerRadius = 17.0f;       // 底托圆角（DIP）
    float blurRadius = 28.0f;         // 毛玻璃高斯模糊半径（DIP）
    float glassOpacity = 0.34f;       // 毛玻璃着底透明度（0.15 ~ 0.90）
    float springResponse = 0.20f;     // 弹簧响应周期（秒）
    float springDamping = 0.82f;      // 弹簧阻尼比
    float separatorWidth = 14.0f;     // 分割线占位宽度（DIP）
    float tooltipDelayMs = 110.0f;    // 悬停气泡弹出延迟（毫秒）
    float hideRevealDelayMs = 120.0f; // 智能隐藏触底唤出延迟（毫秒）

    std::wstring dockTheme = L"sequoia_glass";  // "sequoia_glass" | "obsidian_noir" | "pearl_frost" | "aurora_neon" | "minimal_float"
    std::wstring indicatorStyle = L"dot";       // "dot" | "pill" | "none"
    bool useMacSystemIcons = true;              // 将 Windows 系统内置图标自动替换为 1:1 macOS 原生高清图标

    // ---- Dock 位置与任务栏联动 ----
    std::wstring dockPosition = L"bottom";  // "bottom" | "left" | "right"
    bool followMouseMonitor = false;        // 多显示器随鼠标切换显示屏幕
    std::wstring taskbarMode = L"hide";     // "keep" | "hide" | "appbar"

    // ---- Dock 内置入口与关联音乐播放器 ----
    bool showLaunchpadIcon = true;    // 左侧固定「启动台」入口（展示全部应用并支持固定/取消固定/卸载）
    bool showDockMusic = true;        // Dock 整合音乐播放与实时歌词（点击调起音乐软件，悬停弹出控制卡片）
    std::wstring preferredMusicApp;       // 点击 Dock 音乐图标调起的音乐软件路径（空则自动识别网易云音乐/当前播放器）
    std::wstring preferredMusicAppName;   // 关联音乐软件友好名称
    bool showDockTray = true;         // Dock 右侧系统托盘入口
    bool showDockPower = true;        // Dock 右侧关机/重启/睡眠/锁屏电源中心入口
    bool showRecycleBin = true;       // 右侧显示系统回收站
    bool showDownloadsStack = true;   // 右侧显示「下载」文件夹堆栈
    std::wstring downloadsStackPath;  // 自定义右侧堆栈文件夹路径（空则默认系统“下载”目录）
    std::wstring downloadsStackName;  // 自定义右侧堆栈显示名称（空则默认“下载”）
    std::vector<std::wstring> rightModules = {L"music", L"downloads", L"tray", L"power", L"trash"};
    std::unordered_map<std::wstring, std::wstring> moduleCustomIcons;  // 右侧模块自定义图标映射（id -> path）
    bool showRunningUnpinned = true;  // 分割线右侧显示运行中应用
    // 左侧固定的应用一旦运行（含最小化）就移动到分割线右侧显示，完全关闭后回到左侧。
    // 开启后右侧不再为同一个应用创建重复图标，也不再生成独立的最小化窗口图标。
    bool pinnedAppsMoveToRight = true;
    bool enableBounce = true;         // 点击启动弹性跳动动画
    bool enableTooltip = true;        // 悬停毛玻璃气泡提示
    bool enableWindowPreview = true;  // 悬停运行中应用弹出 DWM 实时缩略图预览
    bool enableMinimizeAnim = true;   // 窗口最小化/恢复动效与右侧缩略图管理
    bool smartHide = false;           // 智能隐藏（有窗口遮挡边缘时自动滑出）
    bool hideOnFullscreen = true;     // 全屏游戏/视频自动隐藏

    // ---- 灵动岛（Dynamic Island：胶囊 / 刘海屏 + 可选通知接管）----
    bool dynamicIslandEnabled = true;        // 启用顶部灵动岛
    std::wstring islandStyle = L"capsule";   // "capsule" (灵动胶囊) | "notch" (MacBook 刘海屏)
    bool islandNotifications = false;        // 开启后系统通知仅从灵动岛弹出；默认关闭以从右上角任务栏弹出

    // ---- 台前调度（Stage Manager）、窗口红黄绿控制与 Alt+Tab 替代 ----
    bool macWindowTrafficLights = true;     // 为系统与应用窗口启用左上角 macOS 红黄绿按钮并隐藏右侧原生 - □ ×
    bool stageManagerEnabled = false;       // 台前调度左侧缩略图条
    bool stageManagerAutoHide = true;       // 台前调度贴边/最大化自动隐藏
    int stageManagerMaxGroups = 5;          // 台前调度左侧最多显示应用组数（3 ~ 7）
    bool replaceAltTabWithStage = false;    // 以台前调度任务切换器替代原生 Alt+Tab（可随时一键恢复原生）
    std::wstring stageSwitcherHotkey = L"alt+tab";  // "alt+tab" | "ctrl+alt+tab" | "alt+q" | "ctrl+alt+s"

    // ---- 顶部菜单栏、后台托盘固定/收缩与自有通知中心 ----
    bool menuBarEnabled = true;             // 顶部 macOS 毛玻璃菜单栏（展示当前账户头像与原色后台应用图标）
    bool menuBarReserveTop = false;         // 菜单栏通过 AppBar 预留顶部 28px 工作区
    bool menuBarTrayCollapsed = false;      // 顶部菜单栏后台应用收缩状态（收缩时仅展示固定项）
    std::vector<std::wstring> pinnedTrayApps;  // 固定在顶部菜单栏的后台应用标识（小写 exe 文件名或规范路径）
    bool showNotificationBanners = true;    // MacDock 自有右上角液态玻璃通知横幅弹窗
    bool suppressNativeToast = true;        // 拦截并隐藏 Windows 原生右下角通知弹窗，统一由 MacDock 接管

    // ---- 多桌面小组件系统（9 款 macOS 桌面组件）----
    bool desktopWidgetsEnabled = false;     // 桌面小组件总开关
    std::wstring weatherCity;               // 天气小组件城市（空为自动定位）
    float launchpadOpacity = 1.0f;          // 桌面启动台背景玻璃不透明度（0.0 ~ 1.0）
    std::vector<WidgetConfig> widgets;      // 可自由添加/移除/拖拽的桌面小组件列表
    std::wstring quickNote;                 // 快捷便签内容（桌面便签小组件直接点击编辑，与通知中心实时同步）

    // ---- 快捷键与热角 ----
    bool enableGlobalHotkeys = true;                // macOS 全局快捷键总开关
    std::wstring launchpadHotkey = L"alt+space";    // 启动台快捷键："alt+space" | "ctrl+alt+l" | "alt+a" | "ctrl+shift+space" | "f4"
    std::wstring spotlightHotkey = L"alt+q";        // Spotlight 聚焦搜索快捷键："alt+q" | "ctrl+alt+f" | "alt+s"
    bool enableHotCorners = false;                  // 屏幕热角（左上角 Mission Control / 右上角启动台）

    std::vector<DockItemConfig> pinned;

    static std::wstring ConfigPath();
    static DockConfig LoadOrCreateDefault();
    static std::vector<WidgetConfig> DefaultWidgets();
    bool Save() const;
};
