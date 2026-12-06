#pragma once

#include <string>
#include <vector>

namespace Launcher {

// 启动应用、文件、文件夹、快捷方式、UWP (shell:AppsFolder\...) 或协议 URI (ms-settings: 等)。
bool Launch(const std::wstring& target, const std::wstring& args = L"");

// 非阻塞启动：将 ShellExecuteEx / UWP 激活放到后台线程执行。
// Dock/菜单栏等 UI 点击路径必须使用此接口，避免商店应用激活或 Shell 卡顿时冻结整个消息循环。
void LaunchAsync(const std::wstring& target, const std::wstring& args = L"");

// 置顶并激活指定窗口（若已最小化自动恢复）。
bool ActivateWindow(HWND hwnd);

// 最小化指定窗口。
bool MinimizeWindow(HWND hwnd);

// 点击运行中应用图标：前台单窗 -> 最小化并返回被最小化窗口句柄；多窗已在前台 -> 循环切到下一窗；否则置顶激活。
HWND ActivateOrToggleApp(const std::vector<HWND>& hwnds);

// 窗口快速排布（供顶部菜单栏「窗口」菜单使用）。
void TileWindow(HWND hwnd, int mode);  // 0=居中, 1=左半屏, 2=右半屏, 3=最大化

// 发送 Win+Key 系统快捷键。
void SendWinKeyCombo(WORD vk);

// 打开 Windows 快捷面板（兜底保留）。
void OpenQuickSettings();
void OpenWifiFlyout();
void OpenBluetoothSettings();
void FocusSystemTray();

// 解析 .lnk 快捷方式指向的真实目标路径（若非 .lnk 则返回展开后的自身路径）。
std::wstring ResolveShortcutTarget(const std::wstring& target);

// 在资源管理器中打开并高亮选中真实目标文件所在位置（支持 .lnk 自动追踪到真实 .exe）。
bool OpenFileLocation(const std::wstring& target);

// 启动指定应用的官方卸载程序（自动匹配 Windows Uninstall 注册表，UWP 应用引导至已安装应用设置）。
bool UninstallApp(const std::wstring& appName, const std::wstring& target, HWND ownerHwnd = nullptr);

// 温和关闭应用的所有窗口（发送 WM_CLOSE）。
void CloseWindowsGracefully(const std::vector<HWND>& hwnds);

// 强制终止进程列表（TerminateProcess）。
void ForceQuitProcesses(const std::vector<DWORD>& pids);

// 清空系统回收站（附带原生确认对话框）。
void EmptyRecycleBin(HWND ownerHwnd = nullptr);

// 通过 IFileOperation 将拖入回收站图标的文件安全移入回收站（支持撤销）。
bool MoveFilesToRecycleBin(const std::vector<std::wstring>& paths, HWND ownerHwnd = nullptr);

}  // namespace Launcher
