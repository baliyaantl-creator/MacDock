#pragma once

#include <atomic>
#include <string>
#include <vector>

struct TrackedWindow {
    HWND hwnd = nullptr;
    DWORD pid = 0;
    std::wstring title;
    bool minimized = false;
    bool foreground = false;
};

struct TrackedApp {
    std::wstring key;           // 聚合键（aumidLower 或 exePathLower）
    std::wstring displayName;   // 友好应用名
    std::wstring exePath;       // 原始 exe 路径
    std::wstring exePathLower;  // 小写 exe 路径
    std::wstring aumid;         // 原始 AUMID
    std::wstring aumidLower;    // 小写 AUMID
    std::vector<TrackedWindow> windows;
    std::vector<DWORD> pids;

    bool HasForeground() const {
        for (const auto& w : windows) {
            if (w.foreground) return true;
        }
        return false;
    }

    HWND PrimaryHwnd() const { return windows.empty() ? nullptr : windows.front().hwnd; }
};

class WindowTracker {
public:
    WindowTracker() = default;
    WindowTracker(const WindowTracker&) = delete;
    WindowTracker& operator=(const WindowTracker&) = delete;
    ~WindowTracker();

    void Start(HWND notifyHwnd, UINT notifyMsg);
    void Stop();

    // 扫描当前系统顶层应用窗口并聚合为 TrackedApp 列表。
    void Refresh();

    const std::vector<TrackedApp>& Apps() const { return m_apps; }
    HWND ForegroundWindow() const { return m_foregroundHwnd; }
    std::wstring ForegroundAppName() const;
    HWND TakeLastMinimizedHwnd();

private:
    static void CALLBACK WinEventProc(HWINEVENTHOOK hook, DWORD event, HWND hwnd, LONG idObject,
                                      LONG idChild, DWORD eventThread, DWORD eventTime);
    void SignalDirty();

    static WindowTracker* s_instance;

    HWND m_notifyHwnd = nullptr;
    UINT m_notifyMsg = 0;
    HWINEVENTHOOK m_hookForeground = nullptr;
    HWINEVENTHOOK m_hookMinimize = nullptr;
    HWINEVENTHOOK m_hookObjectLifecycle = nullptr;
    HWINEVENTHOOK m_hookNameChange = nullptr;
    HWINEVENTHOOK m_hookCloak = nullptr;
    std::atomic<bool> m_dirtyPosted{false};
    std::atomic<HWND> m_lastMinimizedHwnd{nullptr};

    HWND m_foregroundHwnd = nullptr;
    std::vector<TrackedApp> m_apps;
};
