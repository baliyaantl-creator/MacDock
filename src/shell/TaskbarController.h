#pragma once

enum class TaskbarMode {
    Keep,    // 保留原生任务栏共存
    Hide,    // 彻底隐藏原生任务栏并禁止鼠标触底唤起（退出/崩溃自动恢复）
    AppBar,  // 注册系统 AppBar，在屏幕边缘为 Dock 预留工作区避免最大化窗口遮挡
};

class TaskbarController {
public:
    TaskbarController() = default;
    TaskbarController(const TaskbarController&) = delete;
    TaskbarController& operator=(const TaskbarController&) = delete;
    ~TaskbarController();

    void Initialize(HINSTANCE hInst, HWND dockInputHwnd);
    void Apply(TaskbarMode mode, HWND ownerHwnd, HMONITOR monitor, int reserveExtentPx,
               UINT edge = ABE_BOTTOM);
    void EnforceHidden();
    void SetFullscreenPaused(bool fullscreen);
    void RestoreAll();
    void HandleTaskbarCreated();
    void HandleAppBarCallback(WPARAM wParam, LPARAM lParam);

    // 临时切换系统原生任务栏显示/隐藏（随时可一键恢复或重新隐藏）。
    bool IsSystemTaskbarHidden() const { return m_hiddenByUs; }
    void SetSystemTaskbarTemporaryVisible(bool visible);

    TaskbarMode Mode() const { return m_mode; }
    UINT TaskbarCreatedMessage() const { return m_taskbarCreatedMsg; }
    static UINT AppBarCallbackMessage() { return WM_APP + 20; }

    // 紧急静态恢复入口（供未处理异常过滤器调用，确保任务栏绝不永久消失）。
    static void EmergencyRestoreTaskbar();

private:
    static void CALLBACK TaskbarWatchdogProc(HWINEVENTHOOK hook, DWORD event, HWND hwnd, LONG idObject,
                                             LONG idChild, DWORD eventThread, DWORD eventTime);
    static LRESULT CALLBACK GuardWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void SetSystemTaskbarsVisible(bool visible);
    void InstallWatchdog();
    void UninstallWatchdog();
    void UpdateEdgeGuard();
    void RegisterAppBar();
    void UnregisterAppBar();

    HINSTANCE m_hInst = nullptr;
    HWND m_dockInputHwnd = nullptr;
    HWND m_guardHwnd = nullptr;
    HWINEVENTHOOK m_watchdogShowHook = nullptr;
    HWINEVENTHOOK m_watchdogLocHook = nullptr;

    TaskbarMode m_mode = TaskbarMode::Keep;
    HWND m_ownerHwnd = nullptr;
    HMONITOR m_monitor = nullptr;
    int m_reserveExtentPx = 76;
    UINT m_edge = ABE_BOTTOM;
    bool m_appBarRegistered = false;
    bool m_hiddenByUs = false;
    bool m_fullscreenPaused = false;
    bool m_guardVisible = false;
    RECT m_guardRect{};
    HWND m_guardInsertAfter = nullptr;
    UINT m_taskbarCreatedMsg = RegisterWindowMessageW(L"TaskbarCreated");
};
