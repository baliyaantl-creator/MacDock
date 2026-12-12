#include "pch.h"

#include "shell/AppResolver.h"
#include "shell/WindowTracker.h"

WindowTracker* WindowTracker::s_instance = nullptr;

namespace {

struct CachedProcessInfo {
    std::wstring exePath;
    std::wstring exeLower;
    std::wstring aumid;
};

// 合并 exePath 与 AUMID 查询到单次 OpenProcess 句柄中，避免每个窗口重复打开/关闭内核进程对象。
CachedProcessInfo QueryProcessInfo(DWORD pid) {
    CachedProcessInfo info;
    if (pid == 0) return info;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return info;

    wchar_t buf[MAX_PATH * 2]{};
    DWORD len = ARRAYSIZE(buf);
    if (QueryFullProcessImageNameW(h, 0, buf, &len) && len > 0) {
        info.exePath.assign(buf, len);
        info.exeLower = AppResolver::NormalizeLower(info.exePath);
    }

    UINT32 aumidLen = 0;
    if (GetApplicationUserModelId(h, &aumidLen, nullptr) == ERROR_INSUFFICIENT_BUFFER && aumidLen > 1) {
        info.aumid.resize(aumidLen);
        if (GetApplicationUserModelId(h, &aumidLen, info.aumid.data()) == ERROR_SUCCESS) {
            if (!info.aumid.empty() && info.aumid.back() == L'\0') info.aumid.pop_back();
        } else {
            info.aumid.clear();
        }
    }

    CloseHandle(h);
    return info;
}

bool IsIgnoredWindowClass(const wchar_t* cls) {
    if (wcsncmp(cls, L"MacDock", 7) == 0) return true;
    return wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
           wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0 ||
           wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0 ||
           wcscmp(cls, L"ApplicationManager_DesktopShellWindow") == 0 ||
           wcscmp(cls, L"MultitaskingViewFrame") == 0 || wcscmp(cls, L"ForegroundStaging") == 0 ||
           wcscmp(cls, L"Xaml_WindowedPopupClass") == 0;
}

bool IsIgnoredProcessExeLower(const std::wstring& exeLower) {
    if (exeLower.empty()) return false;
    const size_t pos = exeLower.find_last_of(L"\\/");
    const std::wstring_view name =
        (pos == std::wstring::npos) ? std::wstring_view(exeLower) : std::wstring_view(exeLower).substr(pos + 1);
    return name == L"searchhost.exe" || name == L"searchapp.exe" || name == L"startmenuexperiencehost.exe" ||
           name == L"shellexperiencehost.exe" || name == L"textinputhost.exe" || name == L"lockapp.exe" ||
           name == L"widgets.exe" || name == L"screencapturehost.exe";
}

bool IsAppWindow(HWND hwnd, DWORD selfPid, DWORD& outPid) {
    if (!IsWindowVisible(hwnd)) return false;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0 || pid == selfPid) return false;

    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((exStyle & WS_EX_TOOLWINDOW) != 0 && (exStyle & WS_EX_APPWINDOW) == 0) return false;
    if ((exStyle & WS_EX_NOACTIVATE) != 0 && (exStyle & WS_EX_APPWINDOW) == 0) return false;
    if (GetWindow(hwnd, GW_OWNER) != nullptr && (exStyle & WS_EX_APPWINDOW) == 0) return false;

    // 先做纯内存类名与空矩形过滤，再调用跨进程 DWM ALPC（DWMWA_CLOAKED），减少大量无效 DWM 查询
    wchar_t cls[128]{};
    GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
    if (IsIgnoredWindowClass(cls)) return false;

    if (!IsIconic(hwnd)) {
        RECT rc{};
        if (GetWindowRect(hwnd, &rc) && (rc.right <= rc.left || rc.bottom <= rc.top)) {
            return false;
        }
    }

    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
        return false;
    }

    outPid = pid;
    return true;
}

struct EnumContext {
    DWORD selfPid = 0;
    HWND foreground = nullptr;
    std::unordered_map<DWORD, CachedProcessInfo> procCache;
    std::unordered_map<std::wstring, size_t> indexByKey;
    std::vector<TrackedApp> apps;

    const CachedProcessInfo& GetProcessInfo(DWORD pid) {
        auto it = procCache.find(pid);
        if (it != procCache.end()) return it->second;
        return procCache.emplace(pid, QueryProcessInfo(pid)).first->second;
    }
};

BOOL CALLBACK EnumTopWindowProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<EnumContext*>(lParam);
    DWORD pid = 0;
    if (!IsAppWindow(hwnd, ctx->selfPid, pid)) return TRUE;

    const CachedProcessInfo* proc = &ctx->GetProcessInfo(pid);
    if (proc->exeLower.size() >= 24 &&
        proc->exeLower.compare(proc->exeLower.size() - 24, 24, L"applicationframehost.exe") == 0) {
        HWND coreChild = FindWindowExW(hwnd, nullptr, L"Windows.UI.Core.CoreWindow", nullptr);
        if (!coreChild) return TRUE;
        DWORD childPid = 0;
        GetWindowThreadProcessId(coreChild, &childPid);
        if (childPid != 0 && childPid != pid) {
            pid = childPid;
            proc = &ctx->GetProcessInfo(childPid);
        }
    }

    const std::wstring& exePath = proc->exePath;
    const std::wstring& exeLower = proc->exeLower;
    const std::wstring& aumid = proc->aumid;

    if (IsIgnoredProcessExeLower(exeLower)) return TRUE;
    if (exeLower.empty() && aumid.empty()) return TRUE;

    wchar_t titleBuf[256]{};
    GetWindowTextW(hwnd, titleBuf, ARRAYSIZE(titleBuf));
    std::wstring title(titleBuf);
    if (title.empty()) {
        title = exePath.empty() ? aumid : AppResolver::FriendlyNameForPath(exePath);
    }

    const std::wstring aumidLower = AppResolver::NormalizeLower(aumid);
    const std::wstring key = !aumidLower.empty() ? (L"aumid:" + aumidLower) : (L"exe:" + exeLower);

    auto it = ctx->indexByKey.find(key);
    size_t idx = 0;
    if (it == ctx->indexByKey.end()) {
        idx = ctx->apps.size();
        ctx->indexByKey.emplace(key, idx);

        TrackedApp app;
        app.key = key;
        app.exePath = exePath;
        app.exePathLower = exeLower;
        app.aumid = aumid;
        app.aumidLower = aumidLower;
        app.displayName = !exePath.empty() ? AppResolver::FriendlyNameForPath(exePath) : title;
        if (app.displayName.empty()) app.displayName = title;
        ctx->apps.push_back(std::move(app));
    } else {
        idx = it->second;
    }

    auto& app = ctx->apps[idx];
    TrackedWindow win;
    win.hwnd = hwnd;
    win.pid = pid;
    win.title = std::move(title);
    win.minimized = IsIconic(hwnd) != FALSE;
    win.foreground = (hwnd == ctx->foreground);
    app.windows.push_back(std::move(win));

    if (std::find(app.pids.begin(), app.pids.end(), pid) == app.pids.end()) {
        app.pids.push_back(pid);
    }
    return TRUE;
}

}  // namespace

WindowTracker::~WindowTracker() {
    Stop();
}

void WindowTracker::Start(HWND notifyHwnd, UINT notifyMsg) {
    Stop();
    m_notifyHwnd = notifyHwnd;
    m_notifyMsg = notifyMsg;
    s_instance = this;

    constexpr DWORD flags = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS;
    // 精确订阅所需事件，避免订阅涵盖 EVENT_OBJECT_LOCATIONCHANGE / FOCUS / STATECHANGE 的宽范围导致消息队列风暴
    m_hookForeground = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
                                       &WindowTracker::WinEventProc, 0, 0, flags);
    m_hookMinimize = SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND, nullptr,
                                     &WindowTracker::WinEventProc, 0, 0, flags);
    m_hookObjectLifecycle = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_HIDE, nullptr,
                                            &WindowTracker::WinEventProc, 0, 0, flags);
    m_hookNameChange = SetWinEventHook(EVENT_OBJECT_NAMECHANGE, EVENT_OBJECT_NAMECHANGE, nullptr,
                                       &WindowTracker::WinEventProc, 0, 0, flags);
    m_hookCloak = SetWinEventHook(EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED, nullptr,
                                  &WindowTracker::WinEventProc, 0, 0, flags);
    Refresh();
}

void WindowTracker::Stop() {
    auto unhook = [](HWINEVENTHOOK& h) {
        if (h) {
            UnhookWinEvent(h);
            h = nullptr;
        }
    };
    unhook(m_hookForeground);
    unhook(m_hookMinimize);
    unhook(m_hookObjectLifecycle);
    unhook(m_hookNameChange);
    unhook(m_hookCloak);
    if (s_instance == this) s_instance = nullptr;
}

void CALLBACK WindowTracker::WinEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject,
                                          LONG idChild, DWORD, DWORD) {
    if (!s_instance || !hwnd) return;

    if (event == EVENT_SYSTEM_MINIMIZESTART) {
        s_instance->m_lastMinimizedHwnd.store(hwnd);
        s_instance->SignalDirty();
        return;
    }

    if (event >= EVENT_OBJECT_CREATE) {
        if (idObject != OBJID_WINDOW || idChild != CHILDID_SELF) return;
        if (event != EVENT_OBJECT_CREATE && event != EVENT_OBJECT_DESTROY &&
            event != EVENT_OBJECT_SHOW && event != EVENT_OBJECT_HIDE &&
            event != EVENT_OBJECT_NAMECHANGE && event != EVENT_OBJECT_CLOAKED &&
            event != EVENT_OBJECT_UNCLOAKED) {
            return;
        }
        // 过滤 Explorer Shell 窗口 / 不可见工具窗口的噪声事件（特别是高频 NAMECHANGE）
        if (event != EVENT_OBJECT_DESTROY && event != EVENT_OBJECT_HIDE) {
            wchar_t cls[96]{};
            if (GetClassNameW(hwnd, cls, ARRAYSIZE(cls)) > 0 && IsIgnoredWindowClass(cls)) {
                return;
            }
            if (event == EVENT_OBJECT_NAMECHANGE) {
                if (!IsWindowVisible(hwnd)) return;
                const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
                if ((exStyle & WS_EX_TOOLWINDOW) != 0 && (exStyle & WS_EX_APPWINDOW) == 0) return;
                if (GetWindow(hwnd, GW_OWNER) != nullptr && (exStyle & WS_EX_APPWINDOW) == 0) return;
            }
        }
    } else if (event != EVENT_SYSTEM_FOREGROUND && event != EVENT_SYSTEM_MINIMIZEEND) {
        return;
    }

    s_instance->SignalDirty();
}

void WindowTracker::SignalDirty() {
    if (!m_notifyHwnd) return;
    bool expected = false;
    if (m_dirtyPosted.compare_exchange_strong(expected, true)) {
        PostMessageW(m_notifyHwnd, m_notifyMsg, 0, 0);
    }
}

void WindowTracker::Refresh() {
    m_dirtyPosted.store(false);
    m_foregroundHwnd = GetForegroundWindow();

    EnumContext ctx;
    ctx.selfPid = GetCurrentProcessId();
    ctx.foreground = m_foregroundHwnd;
    EnumWindows(&EnumTopWindowProc, reinterpret_cast<LPARAM>(&ctx));
    m_apps = std::move(ctx.apps);
}

std::wstring WindowTracker::ForegroundAppName() const {
    for (const auto& app : m_apps) {
        if (app.HasForeground()) return app.displayName;
    }
    return L"桌面";
}

HWND WindowTracker::TakeLastMinimizedHwnd() {
    return m_lastMinimizedHwnd.exchange(nullptr);
}
