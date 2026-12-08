#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

struct SystemNotificationItem {
    uint64_t id = 0;
    uint32_t winrtId = 0;  // 非 0 表示来自 UserNotificationListener，可直接同步系统移除
    std::wstring appName;
    std::wstring title;
    std::wstring body;
    std::wstring timeText;
    int64_t arrivalFileTime = 0;
};

// 双引擎 Windows 系统通知读取器 + Windows 原生右下角 Toast 弹窗拦截器：
// • 实时拦截并隐藏 ShellExperienceHost 原生底部弹窗，彻底杜绝与底部 Dock 重叠或双弹窗
// • 新通知统一交由 MacDock 右上角菜单栏横幅或顶部灵动岛独占弹出
class NotificationFeed {
public:
    NotificationFeed();
    ~NotificationFeed();

    void RequestRefresh(bool force = false);
    void ResetConnection();
    std::vector<SystemNotificationItem> Items() const;
    size_t UnreadCount() const;
    bool PopNewBanner(SystemNotificationItem& outItem);

    void Dismiss(uint64_t id);
    void ClearAll();

    // 启用或关闭原生右下角 Toast 弹窗自动隐藏（拦截到新通知时向 notifyHwnd 发送 notifyMsg）。
    void ConfigureNativeToastSuppression(bool enabled, HWND notifyHwnd, UINT notifyMsg);

    // 主动清扫当前屏幕上残留的 Windows 原生右下角通知浮窗（应对 Win11 动画复现），返回是否拦截到弹窗。
    bool SuppressVisibleNativeToasts();

    // 极速检测 wpndatabase.db(-wal) 时间戳是否发生变化（<0.05ms），有新通知落库时立即触发刷新！
    bool PollWpnFileChanged();

    // 纯函数解析 Windows Toast XML <text> 载荷（便于单元测试）。
    static void ParseToastXml(const std::wstring& xml, std::wstring& outTitle, std::wstring& outBody);

private:
    struct SharedState {
        mutable std::mutex mutex;
        std::vector<SystemNotificationItem> items;
        std::unordered_set<uint64_t> dismissedIds;
        std::unordered_set<uint64_t> seenIds;
        std::vector<SystemNotificationItem> pendingBanners;
        bool initializedSeen = false;

        // 常驻 MTA 工作线程同步状态（合并刷新/移除请求，彻底杜绝周期性 detach 线程与 MTA 反复销毁）
        std::mutex wakeMutex;
        std::condition_variable wakeCv;
        bool needReset = false;
        bool pendingRefresh = false;
        bool forceRefresh = false;
        bool pendingClearAll = false;
        std::vector<uint32_t> pendingDismissWinrtIds;
        std::atomic<bool> shuttingDown{false};
    };

    void EnsureWorkerStarted();
    static void CALLBACK ToastWinEventProc(HWINEVENTHOOK hook, DWORD event, HWND hwnd, LONG idObject,
                                           LONG idChild, DWORD idEventThread, DWORD dwmsEventTime);
    static void WorkerLoop(const std::shared_ptr<SharedState>& state);

    std::shared_ptr<SharedState> m_state;
    std::mutex m_workerStartMutex;
    std::thread m_worker;
    HWINEVENTHOOK m_toastHook = nullptr;
    HWINEVENTHOOK m_uncloakHook = nullptr;
    bool m_suppressionEnabled = false;
    ULONGLONG m_lastWpnStamp = 0;
    std::wstring m_cachedWpnDbPath;
};
