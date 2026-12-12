#pragma once

#include <string>
#include <vector>

#include "shell/IconExtractor.h"

struct TrayIconEntry {
    std::wstring name;
    std::wstring automationId;
    RECT bounds{};
    bool fromOverflow = false;
};

struct BackgroundTrayApp {
    std::wstring name;          // 友好名称（如 "WorkBuddy" / "KeyBuddy" / "微信" / "Clash Verge"）
    std::wstring pinKey;        // 稳定的小写固定键（去除版本号后缀，如 "weixin" / "keybuddy"）
    std::wstring tooltip;       // 托盘初始提示文本
    std::wstring exePath;       // 完整可执行文件路径
    DWORD pid = 0;              // 正在后台运行的 PID
    HWND mainHwnd = nullptr;    // 可见或隐藏主窗口句柄（若有）
    IconBitmap colorIcon;       // 原始彩色图标
    IconBitmap monoWhiteIcon;   // 单色图标缓存（备用）
    IconBitmap monoDarkIcon;    // 深色单色图标缓存（备用）
};

namespace TrayBridge {

// 通过 Windows UI Automation 安全枚举系统托盘图标（零 Explorer 进程注入，兼容 Win10/11）。
std::vector<TrayIconEntry> EnumerateTrayIcons();

// 枚举当前电脑全部正在后台运行的真实托盘应用（不受隐藏 Windows 原生任务栏影响），保留原始彩色图标。
std::vector<BackgroundTrayApp> EnumerateBackgroundApps(size_t maxCount = 64);

// 点击后台应用图标：优先唤起/切换到其主窗口，或重新拉起单实例托盘主界面（如 WorkBuddy / KeyBuddy）。
bool ActivateOrLaunchBackgroundApp(const BackgroundTrayApp& app);

// 点击 Dock 固定图标且当前无可见窗口时调用：
// 若目标程序已在后台运行并拥有系统托盘图标，直接走原生托盘左键唤醒原已登录实例（绝不重复拉起 exe）；
// 否则通过 Launcher（explorer.exe 委托）正常启动 fallbackTarget。
void ActivateRunningTrayOrLaunchAsync(const std::wstring& resolvedExePath, const std::wstring& displayName,
                                      const std::wstring& fallbackTarget,
                                      const std::wstring& fallbackArgs = L"");

// 触发指定托盘项（优先调用 UIA InvokePattern，失败则安全跳过）。
bool InvokeTrayIcon(const std::wstring& name);

// 在指定屏幕坐标弹出该后台应用自己的原生托盘右键菜单。
// 通过系统托盘 Toolbar 的 TRAYDATA 找到图标隐藏窗口，并发送 WM_RBUTTONUP 回调。
// 返回 false 表示未找到对应托盘图标，调用方可回退到自定义菜单。
bool ShowNativeTrayMenu(const BackgroundTrayApp& app, int screenX, int screenY);

// 将彩色应用图标转换为 macOS 顶部菜单栏单色剪影/线框镂空图标（纯函数，便于测试）。
IconBitmap MakeMonochromeMenuIcon(const IconBitmap& src, bool pureWhite);

}  // namespace TrayBridge
