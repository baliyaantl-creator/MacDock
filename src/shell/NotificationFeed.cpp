#include "pch.h"

#include <winrt/Windows.ApplicationModel.h>

#include "core/Log.h"
#include "core/StringUtil.h"
#include "shell/NotificationFeed.h"

namespace {

namespace wun = winrt::Windows::UI::Notifications;
namespace wunm = winrt::Windows::UI::Notifications::Management;

#ifndef EVENT_OBJECT_UNCLOAKED
#define EVENT_OBJECT_UNCLOAKED 0x8018
#endif

HWND g_toastNotifyHwnd = nullptr;
UINT g_toastNotifyMsg = 0;
ULONGLONG g_lastToastPostMs = 0;

bool ContainsCaseInsensitive(const wchar_t* haystack, const wchar_t* needle) {
    if (!haystack || !needle || !needle[0]) return false;
    const size_t nlen = wcslen(needle);
    for (const wchar_t* p = haystack; *p; ++p) {
        if (_wcsnicmp(p, needle, nlen) == 0) return true;
    }
    return false;
}

bool IsWindowsNativeToastPopup(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return false;

    wchar_t cls[96]{};
    if (!GetClassNameW(hwnd, cls, ARRAYSIZE(cls))) return false;
    const bool isCoreWin = (wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0);
    const bool isXamlHost = (wcscmp(cls, L"XamlExplorerHostIslandWindow") == 0);
    if (!isCoreWin && !isXamlHost) return false;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0) return false;

    bool fromNotifHost = false;
    if (HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t exePath[MAX_PATH * 2]{};
        DWORD sz = ARRAYSIZE(exePath);
        if (QueryFullProcessImageNameW(hp, 0, exePath, &sz)) {
            if (ContainsCaseInsensitive(exePath, L"ShellExperienceHost.exe") ||
                ContainsCaseInsensitive(exePath, L"ShellHost.exe")) {
                fromNotifHost = true;
            }
        }
        CloseHandle(hp);
    }
    if (!fromNotifHost) return false;

    // 使用非阻塞 InternalGetWindowText，避免跨进程 SendMessage 卡死
    wchar_t title[128]{};
    InternalGetWindowText(hwnd, title, ARRAYSIZE(title));

    // 明确排除控制中心 / 开始菜单 / 日历浮窗，绝不误伤
    if (ContainsCaseInsensitive(title, L"控制中心") || ContainsCaseInsensitive(title, L"Quick settings") ||
        ContainsCaseInsensitive(title, L"开始") || ContainsCaseInsensitive(title, L"Start") ||
        ContainsCaseInsensitive(title, L"搜索") || ContainsCaseInsensitive(title, L"Search") ||
        ContainsCaseInsensitive(title, L"操作中心") || ContainsCaseInsensitive(title, L"Action center") ||
        ContainsCaseInsensitive(title, L"通知中心") || ContainsCaseInsensitive(title, L"Notification Center")) {
        return false;
    }

    // Windows 10/11 原生右下角新通知浮窗标题固定为「新通知」或 "New notification"
    const bool titleMatches = (wcsstr(title, L"新通知") != nullptr) ||
                              (_wcsicmp(title, L"New notification") == 0) ||
                              (ContainsCaseInsensitive(title, L"Notification") && wcslen(title) < 28);
    if (titleMatches) return true;

    // 尺寸与象限二次校验（匹配右下角小型 Toast 横幅，兼容动画刚入场滑出右边界的场景）
    RECT rc{};
    if (!GetWindowRect(hwnd, &rc)) return false;
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w < 220 || w > 640 || h < 52 || h > 420) return false;

    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return false;
    const int midX = (mi.rcMonitor.left + mi.rcMonitor.right) / 2;
    const int midY = (mi.rcMonitor.top + mi.rcMonitor.bottom) / 2;
    return rc.left >= midX && rc.top >= midY && rc.left <= mi.rcMonitor.right + 120;
}

void HideNativeToastHwnd(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    // 同时隐藏 + 移出屏幕可视区 + 尝试设置 DWM 隐身，彻底阻断 Win11 原生右下角弹窗闪现
    ShowWindowAsync(hwnd, SW_HIDE);
    SetWindowPos(hwnd, nullptr, -32000, -32000, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_HIDEWINDOW);
    const ULONGLONG now = GetTickCount64();
    if (g_toastNotifyHwnd && g_toastNotifyMsg != 0 && now - g_lastToastPostMs >= 160) {
        g_lastToastPostMs = now;
        PostMessageW(g_toastNotifyHwnd, g_toastNotifyMsg, 0, 0);
    }
}

struct WinSqliteApi {
    using sqlite3 = void;
    using sqlite3_stmt = void;
    using FnOpenV2 = int(__cdecl*)(const char*, sqlite3**, int, const char*);
    using FnClose = int(__cdecl*)(sqlite3*);
    using FnPrepareV2 = int(__cdecl*)(sqlite3*, const char*, int, sqlite3_stmt**, const char**);
    using FnStep = int(__cdecl*)(sqlite3_stmt*);
    using FnFinalize = int(__cdecl*)(sqlite3_stmt*);
    using FnColInt64 = int64_t(__cdecl*)(sqlite3_stmt*, int);
    using FnColText = const unsigned char*(__cdecl*)(sqlite3_stmt*, int);
    using FnColBytes = int(__cdecl*)(sqlite3_stmt*, int);
    using FnColBlob = const void*(__cdecl*)(sqlite3_stmt*, int);

    HMODULE mod = nullptr;
    FnOpenV2 open_v2 = nullptr;
    FnClose close = nullptr;
    FnPrepareV2 prepare_v2 = nullptr;
    FnStep step = nullptr;
    FnFinalize finalize = nullptr;
    FnColInt64 column_int64 = nullptr;
    FnColText column_text = nullptr;
    FnColBytes column_bytes = nullptr;
    FnColBlob column_blob = nullptr;

    bool Load() {
        if (mod) return true;
        mod = LoadLibraryW(L"winsqlite3.dll");
        if (!mod) return false;
        open_v2 = reinterpret_cast<FnOpenV2>(GetProcAddress(mod, "sqlite3_open_v2"));
        close = reinterpret_cast<FnClose>(GetProcAddress(mod, "sqlite3_close"));
        prepare_v2 = reinterpret_cast<FnPrepareV2>(GetProcAddress(mod, "sqlite3_prepare_v2"));
        step = reinterpret_cast<FnStep>(GetProcAddress(mod, "sqlite3_step"));
        finalize = reinterpret_cast<FnFinalize>(GetProcAddress(mod, "sqlite3_finalize"));
        column_int64 = reinterpret_cast<FnColInt64>(GetProcAddress(mod, "sqlite3_column_int64"));
        column_text = reinterpret_cast<FnColText>(GetProcAddress(mod, "sqlite3_column_text"));
        column_bytes = reinterpret_cast<FnColBytes>(GetProcAddress(mod, "sqlite3_column_bytes"));
        column_blob = reinterpret_cast<FnColBlob>(GetProcAddress(mod, "sqlite3_column_blob"));
        return open_v2 && close && prepare_v2 && step && finalize && column_int64 && column_text &&
               column_bytes && column_blob;
    }
};

std::wstring UnescapeXml(std::wstring s) {
    auto replaceAll = [&](const wchar_t* from, const wchar_t* to) {
        size_t pos = 0;
        const size_t flen = wcslen(from);
        const size_t tlen = wcslen(to);
        while ((pos = s.find(from, pos)) != std::wstring::npos) {
            s.replace(pos, flen, to);
            pos += tlen;
        }
    };
    replaceAll(L"&amp;", L"&");
    replaceAll(L"&lt;", L"<");
    replaceAll(L"&gt;", L">");
    replaceAll(L"&quot;", L"\"");
    replaceAll(L"&apos;", L"'");
    return s;
}

std::wstring FormatFileTimeShort(int64_t fileTime) {
    if (fileTime <= 0) return L"刚刚";
    FILETIME ft{};
    ft.dwLowDateTime = static_cast<DWORD>(static_cast<uint64_t>(fileTime) & 0xFFFFFFFFull);
    ft.dwHighDateTime = static_cast<DWORD>(static_cast<uint64_t>(fileTime) >> 32);
    FILETIME localFt{};
    SYSTEMTIME st{}, now{};
    if (!FileTimeToLocalFileTime(&ft, &localFt) || !FileTimeToSystemTime(&localFt, &st)) return L"刚刚";
    GetLocalTime(&now);
    wchar_t buf[32]{};
    if (st.wYear == now.wYear && st.wMonth == now.wMonth && st.wDay == now.wDay) {
        swprintf_s(buf, L"%02u:%02u", st.wHour, st.wMinute);
    } else {
        swprintf_s(buf, L"%u/%u %02u:%02u", st.wMonth, st.wDay, st.wHour, st.wMinute);
    }
    return buf;
}

std::wstring FriendlyHandlerName(const std::wstring& primaryId) {
    if (primaryId.empty()) return L"系统通知";
    std::wstring s = primaryId;
    if (const size_t excl = s.find(L'!'); excl != std::wstring::npos) s = s.substr(0, excl);
    if (const size_t slash = s.find_last_of(L"\\/"); slash != std::wstring::npos) s = s.substr(slash + 1);
    if (const size_t under = s.find(L'_'); under != std::wstring::npos && under > 4) s = s.substr(0, under);
    if (s.rfind(L"electron.app.", 0) == 0 && s.size() > 13) s = s.substr(13);
    if (s.rfind(L"Microsoft.", 0) == 0 && s.size() > 10) s = s.substr(10);
    if (s.rfind(L"Windows.SystemToast.", 0) == 0 && s.size() > 20) s = s.substr(20);
    if (_wcsicmp(s.c_str(), L"SecurityAndMaintenance") == 0) return L"安全与维护";
    if (_wcsicmp(s.c_str(), L"WindowsUpdate") == 0) return L"Windows 更新";
    if (_wcsicmp(s.c_str(), L"ScreenSketch") == 0) return L"截图工具";
    if (_wcsicmp(s.c_str(), L"Explorer") == 0) return L"访达";
    if (_wcsicmp(s.c_str(), L"com.google.gemini.windows") == 0) return L"Gemini";
    return s.empty() ? L"系统通知" : s;
}

bool TryReadWinRtNotifications(const wunm::UserNotificationListener& listener,
                               std::vector<SystemNotificationItem>& out) {
    if (!listener) return false;
    try {
        const auto status = listener.GetAccessStatus();
        if (status != wunm::UserNotificationListenerAccessStatus::Allowed) return false;

        const auto list = listener.GetNotificationsAsync(wun::NotificationKinds::Toast).get();
        if (!list) return false;
        for (const auto& n : list) {
            SystemNotificationItem item;
            item.winrtId = n.Id();
            item.id = 0x100000000ull | static_cast<uint64_t>(n.Id());
            if (const auto app = n.AppInfo()) {
                if (const auto disp = app.DisplayInfo()) {
                    item.appName = std::wstring(disp.DisplayName());
                }
            }
            if (item.appName.empty()) item.appName = L"系统通知";
            item.arrivalFileTime = n.CreationTime().time_since_epoch().count();
            item.timeText = FormatFileTimeShort(item.arrivalFileTime);

            if (const auto notif = n.Notification()) {
                if (const auto visual = notif.Visual()) {
                    if (const auto binding = visual.GetBinding(wun::KnownNotificationBindings::ToastGeneric())) {
                        const auto texts = binding.GetTextElements();
                        for (uint32_t i = 0; i < texts.Size(); ++i) {
                            const std::wstring t(texts.GetAt(i).Text());
                            if (t.empty()) continue;
                            if (item.title.empty()) item.title = t;
                            else {
                                if (!item.body.empty()) item.body += L" · ";
                                item.body += t;
                            }
                        }
                    }
                }
            }
            if (!item.title.empty() || !item.body.empty()) {
                out.push_back(std::move(item));
            }
        }
        return true;
    } catch (...) {
        return false;
    }
}

void ReadWpnDatabaseFallback(const std::wstring& srcDb, std::vector<SystemNotificationItem>& out) {
    static WinSqliteApi sq;
    if (!sq.Load()) return;
    if (srcDb.empty()) return;
    if (GetFileAttributesW(srcDb.c_str()) == INVALID_FILE_ATTRIBUTES) return;

    wchar_t tmpDir[MAX_PATH]{};
    GetTempPathW(ARRAYSIZE(tmpDir), tmpDir);
    const std::wstring snapDb = std::wstring(tmpDir) + L"macdock_wpn_snap.db";
    const std::wstring snapWal = snapDb + L"-wal";
    const std::wstring snapShm = snapDb + L"-shm";
    if (!CopyFileW(srcDb.c_str(), snapDb.c_str(), FALSE)) return;
    CopyFileW((srcDb + L"-wal").c_str(), snapWal.c_str(), FALSE);
    CopyFileW((srcDb + L"-shm").c_str(), snapShm.c_str(), FALSE);

    WinSqliteApi::sqlite3* db = nullptr;
    const std::string snapUtf8 = Str::ToUtf8(snapDb);
    // 对临时快照副本使用 SQLITE_OPEN_READWRITE(2)，确保 SQLite 自动回放 -wal 日志读到毫秒级刚落库的最新通知！
    constexpr int kSqliteOpenReadWrite = 2;
    if (sq.open_v2(snapUtf8.c_str(), &db, kSqliteOpenReadWrite, nullptr) == 0 && db) {
        const char* sql =
            "SELECT n.Id, COALESCE(h.PrimaryId, ''), n.Payload, n.ArrivalTime "
            "FROM Notification n "
            "LEFT JOIN NotificationHandler h ON n.HandlerId = h.RecordId "
            "WHERE n.Type = 'toast' AND n.Payload IS NOT NULL "
            "ORDER BY n.ArrivalTime DESC LIMIT 36;";
        WinSqliteApi::sqlite3_stmt* stmt = nullptr;
        if (sq.prepare_v2(db, sql, -1, &stmt, nullptr) == 0 && stmt) {
            constexpr int kSqliteRow = 100;
            while (sq.step(stmt) == kSqliteRow) {
                const uint64_t rowId = static_cast<uint64_t>(sq.column_int64(stmt, 0));
                const unsigned char* appUtf8 = sq.column_text(stmt, 1);
                const void* payloadPtr = sq.column_blob(stmt, 2);
                const int payloadLen = sq.column_bytes(stmt, 2);
                const int64_t arrival = sq.column_int64(stmt, 3);

                if (!payloadPtr || payloadLen <= 0) continue;
                const std::string payloadStr(static_cast<const char*>(payloadPtr),
                                             static_cast<size_t>(payloadLen));
                std::wstring title, body;
                NotificationFeed::ParseToastXml(Str::FromUtf8(payloadStr), title, body);
                if (title.empty() && body.empty()) continue;

                SystemNotificationItem item;
                item.id = rowId;
                item.appName = FriendlyHandlerName(
                    appUtf8 ? Str::FromUtf8(reinterpret_cast<const char*>(appUtf8)) : L"");
                item.title = std::move(title);
                item.body = std::move(body);
                item.arrivalFileTime = arrival;
                item.timeText = FormatFileTimeShort(arrival);
                out.push_back(std::move(item));
            }
            sq.finalize(stmt);
        }
        sq.close(db);
    }

    DeleteFileW(snapDb.c_str());
    DeleteFileW(snapWal.c_str());
    DeleteFileW(snapShm.c_str());
}

}  // namespace

void NotificationFeed::ParseToastXml(const std::wstring& xml, std::wstring& outTitle,
                                     std::wstring& outBody) {
    outTitle.clear();
    outBody.clear();
    size_t pos = 0;
    while (pos < xml.size()) {
        const size_t open = xml.find(L"<text", pos);
        if (open == std::wstring::npos) break;
        const size_t gt = xml.find(L'>', open);
        if (gt == std::wstring::npos) break;
        if (gt > open && xml[gt - 1] == L'/') {
            pos = gt + 1;
            continue;
        }
        const size_t close = xml.find(L"</text>", gt + 1);
        if (close == std::wstring::npos) break;
        std::wstring val = UnescapeXml(xml.substr(gt + 1, close - gt - 1));
        while (!val.empty() && (val.front() == L' ' || val.front() == L'\r' || val.front() == L'\n')) {
            val.erase(val.begin());
        }
        while (!val.empty() && (val.back() == L' ' || val.back() == L'\r' || val.back() == L'\n')) {
            val.pop_back();
        }
        if (!val.empty()) {
            if (outTitle.empty()) {
                outTitle = std::move(val);
            } else {
                if (!outBody.empty()) outBody += L" · ";
                outBody += val;
            }
        }
        pos = close + 7;
    }
}

NotificationFeed::NotificationFeed() : m_state(std::make_shared<SharedState>()) {}

NotificationFeed::~NotificationFeed() {
    ConfigureNativeToastSuppression(false, nullptr, 0);
    if (m_state) {
        m_state->shuttingDown.store(true);
        {
            std::lock_guard<std::mutex> lock(m_state->wakeMutex);
        }
        m_state->wakeCv.notify_all();
    }
    if (m_worker.joinable()) m_worker.join();
}

void NotificationFeed::EnsureWorkerStarted() {
    std::lock_guard<std::mutex> lock(m_workerStartMutex);
    if (!m_state || m_state->shuttingDown.load()) return;
    if (!m_worker.joinable()) {
        auto state = m_state;
        m_worker = std::thread([state]() { WorkerLoop(state); });
    }
}

void CALLBACK NotificationFeed::ToastWinEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject,
                                                  LONG idChild, DWORD, DWORD) {
    if (idObject != OBJID_WINDOW || idChild != CHILDID_SELF || !hwnd) return;
    if (event != EVENT_OBJECT_SHOW && event != EVENT_OBJECT_CREATE &&
        event != EVENT_OBJECT_LOCATIONCHANGE && event != EVENT_OBJECT_UNCLOAKED &&
        event != EVENT_OBJECT_NAMECHANGE) {
        return;
    }

    if (IsWindowsNativeToastPopup(hwnd)) {
        HideNativeToastHwnd(hwnd);
    }
}

bool NotificationFeed::SuppressVisibleNativeToasts() {
    if (!m_suppressionEnabled) return false;
    bool suppressed = false;
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            if (!IsWindowVisible(hwnd)) return TRUE;
            if (IsWindowsNativeToastPopup(hwnd)) {
                HideNativeToastHwnd(hwnd);
                *reinterpret_cast<bool*>(lp) = true;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&suppressed));
    return suppressed;
}

bool NotificationFeed::PollWpnFileChanged() {
    if (m_cachedWpnDbPath.empty()) {
        const std::wstring localApp = Str::KnownFolder(FOLDERID_LocalAppData);
        if (localApp.empty()) return false;
        m_cachedWpnDbPath = localApp + L"\\Microsoft\\Windows\\Notifications\\wpndatabase.db";
    }

    auto readStamp = [](const std::wstring& path) -> ULONGLONG {
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) return 0;
        const ULONGLONG ft = (static_cast<ULONGLONG>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
                             fad.ftLastWriteTime.dwLowDateTime;
        const ULONGLONG sz = (static_cast<ULONGLONG>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
        return ft ^ (sz * 2654435761ull);
    };

    const ULONGLONG stamp =
        readStamp(m_cachedWpnDbPath) ^ (readStamp(m_cachedWpnDbPath + L"-wal") << 1);
    if (stamp == 0) return false;
    if (m_lastWpnStamp == 0) {
        m_lastWpnStamp = stamp;
        return false;
    }
    if (stamp != m_lastWpnStamp) {
        m_lastWpnStamp = stamp;
        return true;
    }
    return false;
}

void NotificationFeed::ConfigureNativeToastSuppression(bool enabled, HWND notifyHwnd, UINT notifyMsg) {
    m_suppressionEnabled = enabled;
    g_toastNotifyHwnd = notifyHwnd;
    g_toastNotifyMsg = notifyMsg;

    if (!enabled) {
        if (m_toastHook) {
            UnhookWinEvent(m_toastHook);
            m_toastHook = nullptr;
        }
        if (m_uncloakHook) {
            UnhookWinEvent(m_uncloakHook);
            m_uncloakHook = nullptr;
        }
        return;
    }
    if (!m_toastHook) {
        // 覆盖 CREATE / SHOW / REORDER / LOCATIONCHANGE / NAMECHANGE（Win11 复用 CoreWindow 滑入必触发！）
        m_toastHook = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_NAMECHANGE, nullptr,
                                      &NotificationFeed::ToastWinEventProc, 0, 0,
                                      WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    }
    if (!m_uncloakHook) {
        m_uncloakHook = SetWinEventHook(EVENT_OBJECT_UNCLOAKED, EVENT_OBJECT_UNCLOAKED, nullptr,
                                        &NotificationFeed::ToastWinEventProc, 0, 0,
                                        WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    }
    SuppressVisibleNativeToasts();
}

void NotificationFeed::RequestRefresh(bool force) {
    if (!m_state || m_state->shuttingDown.load()) return;
    EnsureWorkerStarted();
    {
        std::lock_guard<std::mutex> lock(m_state->wakeMutex);
        m_state->pendingRefresh = true;
        if (force) m_state->forceRefresh = true;
    }
    m_state->wakeCv.notify_one();
}

void NotificationFeed::ResetConnection() {
    if (!m_state || m_state->shuttingDown.load()) return;
    EnsureWorkerStarted();
    {
        std::lock_guard<std::mutex> lock(m_state->wakeMutex);
        m_state->needReset = true;
        m_state->pendingRefresh = true;
        m_state->forceRefresh = true;
    }
    m_state->wakeCv.notify_one();
}

void NotificationFeed::WorkerLoop(const std::shared_ptr<SharedState>& state) {
    bool apartmentInit = false;
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        apartmentInit = true;
    } catch (...) {
        return;
    }

    std::wstring wpnDbPath;
    if (const std::wstring localApp = Str::KnownFolder(FOLDERID_LocalAppData); !localApp.empty()) {
        wpnDbPath = localApp + L"\\Microsoft\\Windows\\Notifications\\wpndatabase.db";
    }

    wunm::UserNotificationListener listener{nullptr};
    winrt::event_token changedTok{};
    auto revokeListener = [&]() {
        if (listener && changedTok.value != 0) {
            try {
                listener.NotificationChanged(changedTok);
            } catch (...) {
            }
        }
        changedTok = {};
        listener = nullptr;
    };
    auto connectListener = [&]() {
        revokeListener();
        try {
            listener = wunm::UserNotificationListener::Current();
            if (listener && listener.GetAccessStatus() == wunm::UserNotificationListenerAccessStatus::Allowed) {
                std::weak_ptr<SharedState> weakState = state;
                try {
                    changedTok = listener.NotificationChanged([weakState](const auto&, const auto&) {
                        if (auto s = weakState.lock()) {
                            {
                                std::lock_guard<std::mutex> lock(s->wakeMutex);
                                s->pendingRefresh = true;
                                s->forceRefresh = true;
                            }
                            s->wakeCv.notify_one();
                        }
                    });
                } catch (...) {
                    changedTok = {};
                }
            }
        } catch (...) {
            listener = nullptr;
        }
    };
    connectListener();

    auto lastFetch = std::chrono::steady_clock::time_point{};

    while (!state->shuttingDown.load()) {
        bool doReset = false;
        bool doRefresh = false;
        bool doForce = false;
        bool doClearAll = false;
        std::vector<uint32_t> dismissIds;

        {
            std::unique_lock<std::mutex> lock(state->wakeMutex);
            state->wakeCv.wait(lock, [&]() {
                return state->shuttingDown.load() || state->needReset || state->pendingRefresh ||
                       state->pendingClearAll || !state->pendingDismissWinrtIds.empty();
            });
            if (state->shuttingDown.load()) break;

            doReset = state->needReset;
            doRefresh = state->pendingRefresh;
            doForce = state->forceRefresh;
            doClearAll = state->pendingClearAll;
            dismissIds.swap(state->pendingDismissWinrtIds);

            state->needReset = false;
            state->pendingRefresh = false;
            state->forceRefresh = false;
            state->pendingClearAll = false;
        }

        if (doReset) {
            connectListener();
        }

        if (doClearAll && listener) {
            try {
                listener.ClearNotifications();
            } catch (...) {
            }
        } else if (!dismissIds.empty() && listener) {
            for (uint32_t id : dismissIds) {
                try {
                    listener.RemoveNotification(id);
                } catch (...) {
                }
            }
        }

        if (!doRefresh || state->shuttingDown.load()) continue;

        const auto now = std::chrono::steady_clock::now();
        if (!doForce && lastFetch.time_since_epoch().count() > 0 &&
            std::chrono::duration_cast<std::chrono::milliseconds>(now - lastFetch).count() < 1000) {
            continue;
        }
        lastFetch = now;

        std::vector<SystemNotificationItem> fresh;
        if (!TryReadWinRtNotifications(listener, fresh)) {
            ReadWpnDatabaseFallback(wpnDbPath, fresh);
        }

        if (state->shuttingDown.load()) break;
        std::lock_guard<std::mutex> lock(state->mutex);

        std::vector<SystemNotificationItem> filtered;
        filtered.reserve(fresh.size());
        for (auto& item : fresh) {
            if (state->dismissedIds.count(item.id) > 0) continue;
            if (state->initializedSeen && state->seenIds.count(item.id) == 0) {
                state->pendingBanners.push_back(item);
            }
            state->seenIds.insert(item.id);
            filtered.push_back(std::move(item));
        }
        state->initializedSeen = true;
        state->items = std::move(filtered);
    }

    if (listener) {
        try {
            if (changedTok.value != 0) listener.NotificationChanged(changedTok);
        } catch (...) {
        }
        listener = nullptr;
    }
    if (apartmentInit) {
        try {
            winrt::uninit_apartment();
        } catch (...) {
        }
    }
}

std::vector<SystemNotificationItem> NotificationFeed::Items() const {
    if (!m_state) return {};
    std::lock_guard<std::mutex> lock(m_state->mutex);
    return m_state->items;
}

size_t NotificationFeed::UnreadCount() const {
    if (!m_state) return 0;
    std::lock_guard<std::mutex> lock(m_state->mutex);
    return m_state->items.size();
}

bool NotificationFeed::PopNewBanner(SystemNotificationItem& outItem) {
    if (!m_state) return false;
    std::lock_guard<std::mutex> lock(m_state->mutex);
    if (m_state->pendingBanners.empty()) return false;
    outItem = std::move(m_state->pendingBanners.front());
    m_state->pendingBanners.erase(m_state->pendingBanners.begin());
    return true;
}

void NotificationFeed::Dismiss(uint64_t id) {
    if (!m_state) return;
    uint32_t winrtId = 0;
    {
        std::lock_guard<std::mutex> lock(m_state->mutex);
        m_state->dismissedIds.insert(id);
        for (auto it = m_state->items.begin(); it != m_state->items.end(); ++it) {
            if (it->id == id) {
                winrtId = it->winrtId;
                m_state->items.erase(it);
                break;
            }
        }
    }
    if (winrtId != 0) {
        EnsureWorkerStarted();
        {
            std::lock_guard<std::mutex> lock(m_state->wakeMutex);
            m_state->pendingDismissWinrtIds.push_back(winrtId);
        }
        m_state->wakeCv.notify_one();
    }
}

void NotificationFeed::ClearAll() {
    if (!m_state) return;
    bool hadWinRt = false;
    {
        std::lock_guard<std::mutex> lock(m_state->mutex);
        for (const auto& it : m_state->items) {
            m_state->dismissedIds.insert(it.id);
            if (it.winrtId != 0) hadWinRt = true;
        }
        m_state->items.clear();
        m_state->pendingBanners.clear();
    }
    if (hadWinRt) {
        EnsureWorkerStarted();
        {
            std::lock_guard<std::mutex> lock(m_state->wakeMutex);
            m_state->pendingClearAll = true;
        }
        m_state->wakeCv.notify_one();
    }
}
