#include "pch.h"

#include <atomic>
#include <commctrl.h>
#include <cstdlib>

#include "core/Log.h"
#include "core/MathUtil.h"
#include "core/StringUtil.h"
#include "shell/AppResolver.h"
#include "shell/Launcher.h"
#include "shell/TrayBridge.h"

namespace {

struct CachedBgIcon {
    IconBitmap color;
    IconBitmap monoWhite;
    IconBitmap monoDark;
};

std::mutex g_iconCacheMutex;
std::unordered_map<std::wstring, CachedBgIcon> g_bgIconCache;
std::atomic<bool> g_nativeMenuInFlight{false};
std::atomic<ULONGLONG> g_nativeMenuInFlightSince{0};

bool IsUsefulTrayButton(const std::wstring& name) {
    if (name.empty()) return false;
    if (name == L"通知 V 形" || name == L"Notification Chevron" || name == L"Show Hidden Icons") {
        return false;
    }
    return true;
}

bool IsSystemNoiseProcess(const std::wstring& exeNameLower) {
    static const wchar_t* kSkip[] = {
        L"explorer.exe",
        L"macdock.exe",
        L"shellexperiencehost.exe",
        L"startmenuexperiencehost.exe",
        L"searchhost.exe",
        L"searchapp.exe",
        L"textinputhost.exe",
        L"applicationframehost.exe",
        L"monotificationux.exe",
        L"securityhealthsystray.exe",
        L"backgroundtaskhost.exe",
        L"runtimebroker.exe",
        L"dllhost.exe",
        L"svchost.exe",
        L"conhost.exe",
        L"ctfmon.exe",
        L"sihost.exe",
        L"taskhostw.exe",
        L"widgets.exe",
        L"widgetservice.exe",
        L"msedgewebview2.exe",
        L"nvcontainer.exe",
        L"igfxem.exe",
        L"rtkauduservice64.exe",
        L"powershell.exe",
        L"pwsh.exe",
        L"cmd.exe",
        L"officeclicktorun.exe",
        L"jusched.exe",
        L"microsoftedgeupdate.exe",
    };
    for (const wchar_t* s : kSkip) {
        if (exeNameLower == s) return true;
    }
    return false;
}

// 解析 NotifyIconSettings 里可能包含的 KnownFolder GUID 前缀路径（如 {F38BF404-...}\explorer.exe）
std::wstring NormalizeNotifyExecutablePath(const std::wstring& raw) {
    if (raw.empty()) return {};
    std::wstring s = Str::ExpandEnv(raw);
    if (!s.empty() && s.front() == L'{') {
        const size_t close = s.find(L'}');
        if (close != std::wstring::npos) {
            const std::wstring guidStr = s.substr(0, close + 1);
            const std::wstring rest = s.substr(close + 1);
            GUID kfid{};
            if (SUCCEEDED(CLSIDFromString(guidStr.c_str(), &kfid))) {
                const std::wstring base = Str::KnownFolder(kfid);
                if (!base.empty()) s = base + rest;
            }
        }
    }
    return s;
}

std::wstring ComputeTrayPinKey(const std::wstring& exePath) {
    const std::filesystem::path p(exePath);
    std::wstring stem = p.stem().wstring();
    const size_t dash = stem.find(L'-');
    if (dash != std::wstring::npos && dash >= 3 && dash + 1 < stem.size() &&
        stem[dash + 1] >= L'0' && stem[dash + 1] <= L'9') {
        stem = stem.substr(0, dash);
    }
    return AppResolver::NormalizeLower(stem);
}

std::wstring CleanTrayFriendlyName(const std::wstring& exePath, const std::wstring& tooltip) {
    const std::filesystem::path p(exePath);
    std::wstring stem = p.stem().wstring();
    // 清理常见版本号后缀（如 KeyBuddy-3.8.10 -> KeyBuddy）
    const size_t dash = stem.find(L'-');
    if (dash != std::wstring::npos && dash >= 3 && dash + 1 < stem.size() &&
        stem[dash + 1] >= L'0' && stem[dash + 1] <= L'9') {
        stem = stem.substr(0, dash);
    }
    const std::wstring lower = AppResolver::NormalizeLower(stem);
    if (lower == L"weixin" || lower == L"wechat") return L"微信";
    if (lower == L"cloudmusic") return L"网易云音乐";
    if (lower == L"qqmusic") return L"QQ音乐";
    if (lower == L"clash-verge" || lower == L"clash") return L"Clash Verge";
    if (lower == L"gameviewer") return L"UU远程";
    if (lower == L"douyin_tray" || lower == L"douyin") return L"抖音";
    if (lower == L"chrome") return L"Chrome";
    if (lower == L"antigravity") return L"Antigravity";
    if (lower == L"workbuddy") return L"WorkBuddy";
    if (lower == L"geminiapplauncher") return L"Gemini";
    if (lower == L"intelgraphicssoftware") return L"Intel 显卡";
    if (lower == L"onedrive") return L"OneDrive";
    if (lower == L"everything") return L"Everything";
    if (lower == L"listary") return L"Listary";

    if (!tooltip.empty() && tooltip.size() <= 22 && tooltip.find(L'\n') == std::wstring::npos &&
        tooltip.find(L':') == std::wstring::npos) {
        return tooltip;
    }
    return stem.empty() ? L"后台应用" : stem;
}

struct RegisteredTrayPath {
    std::wstring path;
    std::wstring tooltip;
};

wchar_t Rot13Char(wchar_t c) {
    if (c >= L'A' && c <= L'Z') return static_cast<wchar_t>(L'A' + (c - L'A' + 13) % 26);
    if (c >= L'a' && c <= L'z') return static_cast<wchar_t>(L'a' + (c - L'a' + 13) % 26);
    return c;
}

// Windows 10 把托盘注册信息保存在 HKCU\...\TrayNotify\IconStreams：
// UTF-16 二进制 + ASCII 字母 ROT13 混淆。这里只做只读解码与路径扫描，
// 不依赖未公开结构的固定偏移，因此对各个 Win10 版本的记录长度差异更稳健。
void CollectLegacyTrayPaths(std::vector<RegisteredTrayPath>& out) {
    HKEY h = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\TrayNotify",
                      0, KEY_READ, &h) != ERROR_SUCCESS) {
        return;
    }

    DWORD type = 0;
    DWORD cb = 0;
    if (RegQueryValueExW(h, L"IconStreams", nullptr, &type, nullptr, &cb) != ERROR_SUCCESS ||
        type != REG_BINARY || cb < 16) {
        RegCloseKey(h);
        return;
    }
    std::vector<BYTE> blob(cb);
    if (RegQueryValueExW(h, L"IconStreams", nullptr, &type, blob.data(), &cb) != ERROR_SUCCESS) {
        RegCloseKey(h);
        return;
    }
    RegCloseKey(h);

    std::wstring text;
    text.reserve(blob.size() / 2 + 1);
    for (size_t i = 0; i + 1 < blob.size(); i += 2) {
        text.push_back(Rot13Char(static_cast<wchar_t>(blob[i] | (blob[i + 1] << 8))));
    }

    auto isHex = [](wchar_t c) {
        return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F');
    };

    const size_t n = text.size();
    std::unordered_set<std::wstring> seen;
    for (size_t i = 0; i < n;) {
        size_t begin = std::wstring::npos;
        if (text[i] == L'{' && i + 37 < n && text[i + 37] == L'}') {
            // {KnownFolderGUID}\rest\app.exe
            bool isGuid = true;
            for (size_t k = 1; k < 37; ++k) {
                const wchar_t c = text[i + k];
                if (!(isHex(c) || c == L'-')) {
                    isGuid = false;
                    break;
                }
            }
            if (isGuid) begin = i;
        } else if (i + 2 < n && text[i + 1] == L':' && text[i + 2] == L'\\' &&
                   ((text[i] >= L'A' && text[i] <= L'Z') || (text[i] >= L'a' && text[i] <= L'z'))) {
            begin = i;
        }
        if (begin == std::wstring::npos) {
            ++i;
            continue;
        }

        size_t end = begin;
        const size_t limit = std::min(n, begin + 520);
        while (end < limit) {
            const wchar_t c = text[end];
            if (c < 32 || c == L'"' || c == L'<' || c == L'>' || c == L'|' || c == L'*' || c == L'?') break;
            ++end;
        }
        if (end - begin < 6) {
            i = std::max(end, begin + 1);
            continue;
        }

        std::wstring candidate = text.substr(begin, end - begin);
        const std::wstring lower = AppResolver::NormalizeLower(candidate);
        size_t cut = std::wstring::npos;
        for (const wchar_t* ext : {L".exe", L".dll", L".lnk", L".msc", L".cpl", L".bat", L".cmd"}) {
            const size_t pos = lower.find(ext);
            if (pos != std::wstring::npos) {
                const size_t extEnd = pos + wcslen(ext);
                if (cut == std::wstring::npos || extEnd < cut) cut = extEnd;
            }
        }
        if (cut != std::wstring::npos) {
            candidate.resize(cut);
            if (seen.insert(AppResolver::NormalizeLower(candidate)).second) {
                out.push_back({std::move(candidate), L""});
            }
        }
        i = std::max(end, begin + 1);
    }
}

// 收集系统登记的托盘应用可执行文件路径：
// - Windows 11 22H2+：HKCU\Control Panel\NotifyIconSettings
// - Windows 10：回退到 TrayNotify\IconStreams（ROT13）
// 通过 RegQueryInfoKeyW 的 ftLastWriteTime 缓存解析结果，注册表未变更时零子键遍历/零 KnownFolder 解析。
const std::vector<RegisteredTrayPath>& CollectRegisteredTrayPaths() {
    static std::vector<RegisteredTrayPath> s_cached;
    static bool s_hasCache = false;
    static bool s_usedModern = false;
    static DWORD s_cachedSubKeys = 0;
    static FILETIME s_cachedWriteTime{};
    static ULONGLONG s_lastRefreshMs = 0;

    const ULONGLONG now = GetTickCount64();

    HKEY hNotify = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\NotifyIconSettings", 0, KEY_READ, &hNotify) ==
        ERROR_SUCCESS) {
        DWORD subKeys = 0;
        FILETIME ftWrite{};
        if (RegQueryInfoKeyW(hNotify, nullptr, nullptr, nullptr, &subKeys, nullptr, nullptr, nullptr, nullptr,
                             nullptr, nullptr, &ftWrite) == ERROR_SUCCESS &&
            subKeys > 0) {
            if (s_hasCache && s_usedModern && s_cachedSubKeys == subKeys &&
                s_cachedWriteTime.dwLowDateTime == ftWrite.dwLowDateTime &&
                s_cachedWriteTime.dwHighDateTime == ftWrite.dwHighDateTime &&
                (now - s_lastRefreshMs) < 120000) {
                RegCloseKey(hNotify);
                return s_cached;
            }

            std::vector<RegisteredTrayPath> fresh;
            fresh.reserve(subKeys);
            wchar_t subName[128]{};
            for (DWORD idx = 0;; ++idx) {
                DWORD subLen = ARRAYSIZE(subName);
                if (RegEnumKeyExW(hNotify, idx, subName, &subLen, nullptr, nullptr, nullptr, nullptr) !=
                    ERROR_SUCCESS) {
                    break;
                }
                HKEY sub = nullptr;
                if (RegOpenKeyExW(hNotify, subName, 0, KEY_READ, &sub) != ERROR_SUCCESS) continue;

                wchar_t exeBuf[MAX_PATH * 2]{};
                DWORD cbExe = sizeof(exeBuf);
                wchar_t tipBuf[256]{};
                DWORD cbTip = sizeof(tipBuf);
                RegQueryValueExW(sub, L"ExecutablePath", nullptr, nullptr, reinterpret_cast<BYTE*>(exeBuf),
                                 &cbExe);
                RegQueryValueExW(sub, L"InitialTooltip", nullptr, nullptr, reinterpret_cast<BYTE*>(tipBuf),
                                 &cbTip);
                RegCloseKey(sub);

                exeBuf[ARRAYSIZE(exeBuf) - 1] = L'\0';
                tipBuf[ARRAYSIZE(tipBuf) - 1] = L'\0';
                if (exeBuf[0]) {
                    std::wstring norm = NormalizeNotifyExecutablePath(exeBuf);
                    if (!norm.empty()) fresh.push_back({std::move(norm), tipBuf});
                }
            }
            RegCloseKey(hNotify);
            s_cached = std::move(fresh);
            s_hasCache = true;
            s_usedModern = true;
            s_cachedSubKeys = subKeys;
            s_cachedWriteTime = ftWrite;
            s_lastRefreshMs = now;
            return s_cached;
        }
        RegCloseKey(hNotify);
    }

    // 现代键不存在（Win10）或为空时，回退到传统的 IconStreams，同样按键修改时间缓存。
    FILETIME legacyWrite{};
    bool hasLegacyWrite = false;
    HKEY hLegacy = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\TrayNotify",
                      0, KEY_READ, &hLegacy) == ERROR_SUCCESS) {
        hasLegacyWrite =
            (RegQueryInfoKeyW(hLegacy, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                              nullptr, nullptr, &legacyWrite) == ERROR_SUCCESS);
        RegCloseKey(hLegacy);
    }
    if (s_hasCache && !s_usedModern && hasLegacyWrite &&
        s_cachedWriteTime.dwLowDateTime == legacyWrite.dwLowDateTime &&
        s_cachedWriteTime.dwHighDateTime == legacyWrite.dwHighDateTime &&
        (now - s_lastRefreshMs) < 120000) {
        return s_cached;
    }

    std::vector<RegisteredTrayPath> fresh;
    CollectLegacyTrayPaths(fresh);
    for (auto& item : fresh) {
        item.path = NormalizeNotifyExecutablePath(item.path);
    }
    s_cached = std::move(fresh);
    s_hasCache = true;
    s_usedModern = false;
    s_cachedSubKeys = 0;
    s_cachedWriteTime = legacyWrite;
    s_lastRefreshMs = now;
    return s_cached;
}

void CollectFromHwnd(IUIAutomation* uia, HWND rootHwnd, bool fromOverflow,
                     std::vector<TrayIconEntry>& out) {
    if (!uia || !rootHwnd || !IsWindow(rootHwnd)) return;

    winrt::com_ptr<IUIAutomationElement> rootEl;
    if (FAILED(uia->ElementFromHandle(rootHwnd, rootEl.put())) || !rootEl) return;

    VARIANT varBtn{};
    varBtn.vt = VT_I4;
    varBtn.lVal = UIA_ButtonControlTypeId;
    winrt::com_ptr<IUIAutomationCondition> cond;
    if (FAILED(uia->CreatePropertyCondition(UIA_ControlTypePropertyId, varBtn, cond.put())) || !cond) return;

    winrt::com_ptr<IUIAutomationElementArray> found;
    if (FAILED(rootEl->FindAll(TreeScope_Descendants, cond.get(), found.put())) || !found) return;

    int count = 0;
    found->get_Length(&count);
    for (int i = 0; i < count && out.size() < 24; ++i) {
        winrt::com_ptr<IUIAutomationElement> el;
        if (FAILED(found->GetElement(i, el.put())) || !el) continue;

        BSTR bName = nullptr;
        el->get_CurrentName(&bName);
        std::wstring name = bName ? std::wstring(bName) : L"";
        if (bName) SysFreeString(bName);
        if (!IsUsefulTrayButton(name)) continue;

        BSTR bAid = nullptr;
        el->get_CurrentAutomationId(&bAid);
        std::wstring aid = bAid ? std::wstring(bAid) : L"";
        if (bAid) SysFreeString(bAid);

        if (!fromOverflow && aid.find(L"Appid:") == 0) continue;
        if (aid == L"StartButton" || aid == L"SearchButton" || aid == L"TaskViewButton" ||
            aid == L"WidgetsButton") {
            continue;
        }

        bool dup = false;
        for (const auto& existing : out) {
            if (existing.name == name) {
                dup = true;
                break;
            }
        }
        if (dup) continue;

        TrayIconEntry entry;
        entry.name = std::move(name);
        entry.automationId = std::move(aid);
        el->get_CurrentBoundingRectangle(&entry.bounds);
        entry.fromOverflow = fromOverflow;
        out.push_back(std::move(entry));
    }
}

bool TryInvokeInHwnd(IUIAutomation* uia, HWND rootHwnd, const std::wstring& targetName) {
    if (!uia || !rootHwnd || !IsWindow(rootHwnd)) return false;

    winrt::com_ptr<IUIAutomationElement> rootEl;
    if (FAILED(uia->ElementFromHandle(rootHwnd, rootEl.put())) || !rootEl) return false;

    VARIANT varName{};
    varName.vt = VT_BSTR;
    varName.bstrVal = SysAllocString(targetName.c_str());
    winrt::com_ptr<IUIAutomationCondition> cond;
    const HRESULT hr = uia->CreatePropertyCondition(UIA_NamePropertyId, varName, cond.put());
    SysFreeString(varName.bstrVal);
    if (FAILED(hr) || !cond) return false;

    winrt::com_ptr<IUIAutomationElement> el;
    if (FAILED(rootEl->FindFirst(TreeScope_Descendants, cond.get(), el.put())) || !el) return false;

    winrt::com_ptr<IUIAutomationInvokePattern> inv;
    if (SUCCEEDED(el->GetCurrentPatternAs(UIA_InvokePatternId, IID_PPV_ARGS(inv.put()))) && inv) {
        return SUCCEEDED(inv->Invoke());
    }
    return false;
}

// ---- 原生托盘右键菜单 ----

// explorer 托盘 Toolbar 的按钮 dwData 指向的 TRAYDATA 头部（x64 偏移：hwnd/uID/callback/flags/uVersion）。
#pragma pack(push, 1)
struct TrayDataHeadMin {
    HWND hwnd;
    UINT uID;
    UINT uCallbackMessage;
};

struct TrayDataHead {
    HWND hwnd;
    UINT uID;
    UINT uCallbackMessage;
    DWORD reserved0;
    UINT uVersion;
};
#pragma pack(pop)
#ifdef _WIN64
static_assert(sizeof(TrayDataHeadMin) == 16, "Unexpected TrayDataHeadMin x64 layout");
static_assert(sizeof(TrayDataHead) == 24, "Unexpected TrayDataHead x64 layout");
#endif

struct NativeTrayButton {
    HWND ownerHwnd = nullptr;
    UINT uID = 0;
    UINT callbackMessage = 0;
    UINT uVersion = 0;
    bool hasVersion = false;
    DWORD ownerPid = 0;
    HWND toolbar = nullptr;
    int index = -1;
    RECT clientRect{};
    std::wstring tooltip;
};

HWND FindAncestorByClass(HWND hwnd, const wchar_t* className) {
    while (hwnd) {
        wchar_t cls[64]{};
        GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
        if (_wcsicmp(cls, className) == 0) return hwnd;
        hwnd = GetParent(hwnd);
    }
    return nullptr;
}

// Windows 10 任务栏「显示隐藏的图标」^ 按钮：TrayNotifyWnd 下第一个 Button 子窗口。
// 直接 ShowWindow 溢出窗口只会得到一个 0x0 的空窗口（Explorer 不会为其排版），
// 必须通过点击 ^ 按钮让 Explorer 自己完成显示与图标布局。
HWND FindOverflowToggleButton() {
    HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!tray) return nullptr;
    HWND notify = FindWindowExW(tray, nullptr, L"TrayNotifyWnd", nullptr);
    if (!notify) return nullptr;
    HWND child = nullptr;
    while ((child = FindWindowExW(notify, child, L"Button", nullptr)) != nullptr) {
        RECT rc{};
        if (GetWindowRect(child, &rc)) {
            const int w = rc.right - rc.left;
            if (w > 0 && w <= 40) return child;
        }
    }
    return nullptr;
}

void CollectToolbarsDeep(HWND parent, std::vector<HWND>& out) {
    if (!parent) return;
    HWND child = nullptr;
    while ((child = FindWindowExW(parent, child, nullptr, nullptr)) != nullptr) {
        wchar_t cls[64]{};
        GetClassNameW(child, cls, ARRAYSIZE(cls));
        if (_wcsicmp(cls, L"ToolbarWindow32") == 0 &&
            std::find(out.begin(), out.end(), child) == out.end()) {
            out.push_back(child);
        }
        CollectToolbarsDeep(child, out);
    }
}

void CollectToolbarTrayButtons(HWND toolbar, std::vector<NativeTrayButton>& out) {
    if (!toolbar || !IsWindow(toolbar)) return;
    DWORD pid = 0;
    GetWindowThreadProcessId(toolbar, &pid);
    if (!pid) return;

    HANDLE proc = OpenProcess(PROCESS_VM_OPERATION | PROCESS_VM_READ | PROCESS_VM_WRITE, FALSE, pid);
    if (!proc) return;
    constexpr SIZE_T kRemoteSize = 0x1000;
    LPVOID remote = VirtualAllocEx(proc, nullptr, kRemoteSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote) {
        CloseHandle(proc);
        return;
    }

    const int count = static_cast<int>(SendMessageW(toolbar, TB_BUTTONCOUNT, 0, 0));
    for (int i = 0; i < count; ++i) {
        TBBUTTON tb{};
        SIZE_T read = 0;
        if (!SendMessageW(toolbar, TB_GETBUTTON, i, reinterpret_cast<LPARAM>(remote))) continue;
        if (!ReadProcessMemory(proc, remote, &tb, sizeof(tb), &read) || read != sizeof(tb)) continue;
        if ((tb.fsState & TBSTATE_HIDDEN) != 0 || (tb.fsStyle & BTNS_SEP) != 0) continue;
        if (!tb.dwData) continue;

        TrayDataHead td{};
        bool hasVersion = false;
        if (ReadProcessMemory(proc, reinterpret_cast<LPCVOID>(tb.dwData), &td, sizeof(td), &read) &&
            read == sizeof(td) && td.hwnd) {
            hasVersion = (td.uVersion == 0 || td.uVersion == 3 || td.uVersion == 4);
        } else {
            TrayDataHeadMin tdMin{};
            if (!ReadProcessMemory(proc, reinterpret_cast<LPCVOID>(tb.dwData), &tdMin, sizeof(tdMin), &read) ||
                read != sizeof(tdMin) || !tdMin.hwnd) {
                continue;
            }
            td.hwnd = tdMin.hwnd;
            td.uID = tdMin.uID;
            td.uCallbackMessage = tdMin.uCallbackMessage;
        }

        NativeTrayButton button;
        button.ownerHwnd = td.hwnd;
        button.uID = td.uID;
        button.callbackMessage = td.uCallbackMessage;
        button.uVersion = td.uVersion;
        button.hasVersion = hasVersion;
        button.toolbar = toolbar;
        button.index = i;
        GetWindowThreadProcessId(td.hwnd, &button.ownerPid);

        RECT rc{};
        if (SendMessageW(toolbar, TB_GETITEMRECT, i, reinterpret_cast<LPARAM>(remote))) {
            if (ReadProcessMemory(proc, remote, &rc, sizeof(rc), &read) && read == sizeof(rc)) {
                button.clientRect = rc;
            }
        }

        wchar_t textBuf[MAX_PATH]{};
        const LRESULT textLen =
            SendMessageW(toolbar, TB_GETBUTTONTEXTW, tb.idCommand, reinterpret_cast<LPARAM>(remote));
        if (textLen > 0) {
            const SIZE_T chars = std::min<SIZE_T>(
                static_cast<SIZE_T>(textLen) + 1, ARRAYSIZE(textBuf));
            if (ReadProcessMemory(proc, remote, textBuf, chars * sizeof(wchar_t), &read)) {
                textBuf[ARRAYSIZE(textBuf) - 1] = L'\0';
                button.tooltip = textBuf;
            }
        }
        out.push_back(std::move(button));
    }

    VirtualFreeEx(proc, remote, 0, MEM_RELEASE);
    CloseHandle(proc);
}

std::wstring ProcessImagePathLower(DWORD pid) {
    if (pid == 0) return {};
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return {};
    wchar_t buf[MAX_PATH * 2]{};
    DWORD len = ARRAYSIZE(buf);
    std::wstring out;
    if (QueryFullProcessImageNameW(h, 0, buf, &len) && len > 0) out.assign(buf, len);
    CloseHandle(h);
    return AppResolver::NormalizeLower(out);
}

std::wstring ProcessImagePathLowerCached(DWORD pid, std::unordered_map<DWORD, std::wstring>& cache) {
    if (pid == 0) return {};
    if (auto it = cache.find(pid); it != cache.end()) return it->second;
    std::wstring res = ProcessImagePathLower(pid);
    cache.emplace(pid, res);
    return res;
}

// 精确评分匹配：PID / 可执行文件全路径 / 文件名严格优先；
// 当能查到按钮真实进程路径且与目标不符时，绝不退回模糊 tooltip 匹配（避免“QQ”误点成“QQ音乐”）。
int NativeButtonMatchScore(const NativeTrayButton& button, const BackgroundTrayApp& app,
                           std::unordered_map<DWORD, std::wstring>& pidPathCache) {
    if (app.pid != 0 && button.ownerPid == app.pid) return 100;

    const std::wstring wantExe = AppResolver::NormalizeLower(app.exePath);
    const std::wstring wantName =
        wantExe.empty() ? L"" : AppResolver::NormalizeLower(std::filesystem::path(app.exePath).filename().wstring());

    std::wstring haveExe;
    if (button.ownerPid != 0) {
        haveExe = ProcessImagePathLowerCached(button.ownerPid, pidPathCache);
        if (!haveExe.empty()) {
            if (!wantExe.empty() && haveExe == wantExe) return 90;
            const std::wstring haveName =
                AppResolver::NormalizeLower(std::filesystem::path(haveExe).filename().wstring());
            if (!wantName.empty() && haveName == wantName) return 80;
            // 明确属于另一个不同可执行文件的托盘图标，直接排除
            if (!wantExe.empty() || !wantName.empty()) return 0;
        }
    }

    if (!button.tooltip.empty()) {
        const std::wstring tip = AppResolver::NormalizeLower(button.tooltip);
        const std::wstring display = AppResolver::NormalizeLower(app.name);
        const std::wstring appTip = AppResolver::NormalizeLower(app.tooltip);
        if (!appTip.empty() && tip == appTip) return 60;
        if (!display.empty() && tip == display) return 55;
        if (!appTip.empty() && appTip.size() >= 3 && tip.find(appTip) != std::wstring::npos) return 40;
        if (!display.empty() && display.size() >= 3 && tip.find(display) != std::wstring::npos) return 30;
    }
    return 0;
}

bool SelectBestMatchingButton(const std::vector<NativeTrayButton>& buttons, const BackgroundTrayApp& app,
                              NativeTrayButton& outBest, bool requireNonEmptyRect = true) {
    std::unordered_map<DWORD, std::wstring> pidPathCache;
    int bestScore = 0;
    for (const auto& button : buttons) {
        if (requireNonEmptyRect &&
            (button.clientRect.right <= button.clientRect.left ||
             button.clientRect.bottom <= button.clientRect.top)) {
            continue;
        }
        int score = NativeButtonMatchScore(button, app, pidPathCache);
        if (score <= 0) continue;
        if (!requireNonEmptyRect) {
            // 直发 owner 回调时优先选择句柄有效、回调消息与版本字段可用的按钮
            if (!button.ownerHwnd || !IsWindow(button.ownerHwnd) || button.callbackMessage < WM_USER) {
                continue;
            }
            if (button.hasVersion) score += 2;
        }
        if (score > bestScore) {
            bestScore = score;
            outBest = button;
            if (bestScore >= 102) break;
        }
    }
    return bestScore > 0;
}

bool QueryTrayIconRect(const NativeTrayButton& btn, RECT& outRect) {
    outRect = {};
    if (!btn.ownerHwnd || !IsWindow(btn.ownerHwnd)) return false;
    NOTIFYICONIDENTIFIER nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = btn.ownerHwnd;
    nid.uID = btn.uID;
    return SUCCEEDED(Shell_NotifyIconGetRect(&nid, &outRect));
}

bool CanQueryTrayIconRect(const NativeTrayButton& btn) {
    RECT rc{};
    return QueryTrayIconRect(btn, rc);
}

void CollectVisibleTopLevelWindowsForPid(DWORD pid, std::unordered_set<HWND>& out) {
    if (pid == 0) return;
    struct Ctx {
        DWORD pid;
        std::unordered_set<HWND>* out;
    } ctx{pid, &out};
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(lp);
            DWORD wpid = 0;
            GetWindowThreadProcessId(hwnd, &wpid);
            if (wpid == c->pid && IsWindowVisible(hwnd)) {
                c->out->insert(hwnd);
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
}

bool HasOwnerMenuOrPopupAppeared(DWORD ownerPid, DWORD ownerTid, HWND origFg,
                                 const std::unordered_set<HWND>& initialVisible) {
    GUITHREADINFO gti{};
    gti.cbSize = sizeof(gti);
    if (ownerTid != 0 && GetGUIThreadInfo(ownerTid, &gti) &&
        ((gti.flags & GUI_POPUPMENUMODE) != 0 || gti.hwndMenuOwner != nullptr)) {
        return true;
    }
    gti = {};
    gti.cbSize = sizeof(gti);
    if (GetGUIThreadInfo(0, &gti) &&
        ((gti.flags & GUI_POPUPMENUMODE) != 0 || gti.hwndMenuOwner != nullptr)) {
        return true;
    }
    if (ownerPid != 0) {
        HWND fg = GetForegroundWindow();
        if (fg && fg != origFg) {
            DWORD fgPid = 0;
            GetWindowThreadProcessId(fg, &fgPid);
            if (fgPid == ownerPid) return true;
        }
        std::unordered_set<HWND> current;
        CollectVisibleTopLevelWindowsForPid(ownerPid, current);
        for (HWND hwnd : current) {
            if (initialVisible.find(hwnd) == initialVisible.end()) return true;
        }
    }
    return false;
}

bool WaitForOwnerMenuObserved(DWORD ownerPid, DWORD ownerTid, HWND origFg,
                              const std::unordered_set<HWND>& initialVisible, DWORD maxWaitMs) {
    const ULONGLONG deadline = GetTickCount64() + maxWaitMs;
    while (GetTickCount64() < deadline) {
        if (HasOwnerMenuOrPopupAppeared(ownerPid, ownerTid, origFg, initialVisible)) {
            Sleep(35);
            return true;
        }
        Sleep(15);
    }
    return HasOwnerMenuOrPopupAppeared(ownerPid, ownerTid, origFg, initialVisible);
}

bool SendOwnerTrayRightCallback(const NativeTrayButton& btn, int screenX, int screenY) {
    if (!btn.ownerHwnd || !IsWindow(btn.ownerHwnd) || btn.callbackMessage < WM_USER || !btn.hasVersion) {
        return false;
    }
    if (btn.uVersion != 0 && btn.uVersion != 3 && btn.uVersion != 4) return false;
    if (btn.uVersion == 4 && btn.uID > 0xFFFFu) return false;

    if (btn.ownerPid != 0) AllowSetForegroundWindow(btn.ownerPid);

    bool ok = false;
    if (btn.uVersion == 4) {
        const WPARAM wp = MAKEWPARAM(static_cast<WORD>(static_cast<SHORT>(screenX)),
                                     static_cast<WORD>(static_cast<SHORT>(screenY)));
        ok = PostMessageW(btn.ownerHwnd, btn.callbackMessage, wp,
                          MAKELPARAM(WM_RBUTTONDOWN, btn.uID)) != FALSE;
        ok = (PostMessageW(btn.ownerHwnd, btn.callbackMessage, wp,
                           MAKELPARAM(WM_RBUTTONUP, btn.uID)) != FALSE) && ok;
        ok = (PostMessageW(btn.ownerHwnd, btn.callbackMessage, wp,
                           MAKELPARAM(WM_CONTEXTMENU, btn.uID)) != FALSE) && ok;
    } else {
        const WPARAM wp = static_cast<WPARAM>(btn.uID);
        ok = PostMessageW(btn.ownerHwnd, btn.callbackMessage, wp, WM_RBUTTONDOWN) != FALSE;
        ok = (PostMessageW(btn.ownerHwnd, btn.callbackMessage, wp, WM_RBUTTONUP) != FALSE) && ok;
        if (btn.uVersion == 3) {
            ok = (PostMessageW(btn.ownerHwnd, btn.callbackMessage, wp, WM_CONTEXTMENU) != FALSE) && ok;
        }
    }
    return ok;
}

bool TryAcquireNativeTrayOp() {
    bool expected = false;
    if (!g_nativeMenuInFlight.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return false;
    }
    g_nativeMenuInFlightSince.store(GetTickCount64(), std::memory_order_relaxed);
    return true;
}

void WaitAfterNativeTrayRightClick() {
    // 等待目标应用进入原生菜单追踪态（GUI_POPUPMENUMODE），避免过早关掉溢出面板打断慢启动菜单。
    const ULONGLONG deadline = GetTickCount64() + 450;
    bool menuObserved = false;
    while (GetTickCount64() < deadline) {
        GUITHREADINFO gti{};
        gti.cbSize = sizeof(gti);
        if (GetGUIThreadInfo(0, &gti) && (gti.flags & GUI_POPUPMENUMODE) != 0) {
            menuObserved = true;
            break;
        }
        Sleep(25);
    }
    Sleep(menuObserved ? 100 : 120);
}

void SendDirectToolbarRightClick(const NativeTrayButton& btn) {
    if (!btn.toolbar || !IsWindow(btn.toolbar)) return;
    const int cx = (btn.clientRect.left + btn.clientRect.right) / 2;
    const int cy = (btn.clientRect.top + btn.clientRect.bottom) / 2;
    const LPARAM lp = MAKELPARAM(cx, cy);
    if (btn.ownerPid != 0) AllowSetForegroundWindow(btn.ownerPid);
    PostMessageW(btn.toolbar, WM_MOUSEMOVE, 0, lp);
    PostMessageW(btn.toolbar, WM_RBUTTONDOWN, MK_RBUTTON, lp);
    PostMessageW(btn.toolbar, WM_RBUTTONUP, 0, lp);
}

void SendDirectToolbarLeftClick(const NativeTrayButton& btn, bool doubleClick) {
    if (!btn.toolbar || !IsWindow(btn.toolbar)) return;
    const int cx = (btn.clientRect.left + btn.clientRect.right) / 2;
    const int cy = (btn.clientRect.top + btn.clientRect.bottom) / 2;
    const LPARAM lp = MAKELPARAM(cx, cy);
    if (btn.ownerPid != 0) AllowSetForegroundWindow(btn.ownerPid);
    PostMessageW(btn.toolbar, WM_MOUSEMOVE, 0, lp);
    PostMessageW(btn.toolbar, WM_LBUTTONDOWN, MK_LBUTTON, lp);
    PostMessageW(btn.toolbar, WM_LBUTTONUP, 0, lp);
    if (doubleClick) {
        PostMessageW(btn.toolbar, WM_LBUTTONDBLCLK, MK_LBUTTON, lp);
        PostMessageW(btn.toolbar, WM_LBUTTONUP, 0, lp);
    }
}

void SendOwnerTrayLeftCallback(const NativeTrayButton& btn, bool version4) {
    if (!btn.ownerHwnd || !IsWindow(btn.ownerHwnd) || btn.callbackMessage < WM_USER) return;
    if (btn.ownerPid != 0) AllowSetForegroundWindow(btn.ownerPid);
    if (version4) {
        POINT pt{};
        GetCursorPos(&pt);
        const WPARAM wp = MAKEWPARAM(static_cast<WORD>(pt.x), static_cast<WORD>(pt.y));
        PostMessageW(btn.ownerHwnd, btn.callbackMessage, wp, MAKELPARAM(WM_LBUTTONDOWN, btn.uID));
        PostMessageW(btn.ownerHwnd, btn.callbackMessage, wp, MAKELPARAM(WM_LBUTTONUP, btn.uID));
        PostMessageW(btn.ownerHwnd, btn.callbackMessage, wp, MAKELPARAM(NIN_SELECT, btn.uID));
    } else {
        PostMessageW(btn.ownerHwnd, btn.callbackMessage, static_cast<WPARAM>(btn.uID), WM_LBUTTONDOWN);
        PostMessageW(btn.ownerHwnd, btn.callbackMessage, static_cast<WPARAM>(btn.uID), WM_LBUTTONUP);
        PostMessageW(btn.ownerHwnd, btn.callbackMessage, static_cast<WPARAM>(btn.uID), WM_LBUTTONDBLCLK);
        PostMessageW(btn.ownerHwnd, btn.callbackMessage, static_cast<WPARAM>(btn.uID), WM_LBUTTONUP);
    }
}

bool IsSafeActivatableMainWindow(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return false;
    const bool visible = IsWindowVisible(hwnd) != FALSE;
    const bool iconic = IsIconic(hwnd) != FALSE;
    // 绝不从外部强行 ShowWindow 隐藏到托盘的窗口（!visible && !iconic），否则容易绕过
    // Electron/Qt/DirectUI 的托盘恢复流程或拉起内部隐藏辅助窗口，导致目标应用无响应。
    if (!visible && !iconic) return false;
    if (GetWindow(hwnd, GW_OWNER) != nullptr) return false;
    const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((ex & WS_EX_TOOLWINDOW) != 0) return false;
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    if ((style & WS_DISABLED) != 0) return false;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
        return false;
    }
    wchar_t title[128]{};
    InternalGetWindowText(hwnd, title, ARRAYSIZE(title));
    if (!title[0]) return false;
    if (!iconic) {
        RECT rc{};
        if (!GetWindowRect(hwnd, &rc) || (rc.right - rc.left) < 60 || (rc.bottom - rc.top) < 40) {
            return false;
        }
    }
    return true;
}

std::unordered_set<DWORD> CollectAppPids(const BackgroundTrayApp& app) {
    std::unordered_set<DWORD> pids;
    if (app.pid != 0) pids.insert(app.pid);

    const std::wstring wantPath = AppResolver::NormalizeLower(app.exePath);
    const std::wstring wantName =
        wantPath.empty() ? L""
                         : AppResolver::NormalizeLower(std::filesystem::path(app.exePath).filename().wstring());
    if (!wantPath.empty() || !wantName.empty()) {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W pe{};
            pe.dwSize = sizeof(pe);
            if (Process32FirstW(snap, &pe)) {
                do {
                    if (pe.th32ProcessID <= 4) continue;
                    const std::wstring procName = AppResolver::NormalizeLower(pe.szExeFile);
                    if (!wantName.empty() && procName != wantName) continue;
                    if (!wantPath.empty()) {
                        std::wstring fullPath;
                        if (HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID)) {
                            wchar_t buf[MAX_PATH * 2]{};
                            DWORD sz = ARRAYSIZE(buf);
                            if (QueryFullProcessImageNameW(hp, 0, buf, &sz)) fullPath = buf;
                            CloseHandle(hp);
                        }
                        if (!fullPath.empty() && AppResolver::NormalizeLower(fullPath) != wantPath) continue;
                    }
                    pids.insert(pe.th32ProcessID);
                } while (Process32NextW(snap, &pe));
            }
            CloseHandle(snap);
        }
    }
    return pids;
}

HWND FindLiveVisibleWindowForApp(const BackgroundTrayApp& app,
                                 const std::unordered_set<DWORD>* precollectedPids = nullptr) {
    std::unordered_set<DWORD> ownedPids;
    const std::unordered_set<DWORD>* pidsPtr = precollectedPids;
    if (!pidsPtr) {
        ownedPids = CollectAppPids(app);
        pidsPtr = &ownedPids;
    }
    if (pidsPtr->empty()) return nullptr;

    struct SearchCtx {
        const std::unordered_set<DWORD>* pids = nullptr;
        HWND bestVisible = nullptr;
        HWND bestIconic = nullptr;
    } ctx{pidsPtr, nullptr, nullptr};

    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<SearchCtx*>(lp);
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (pid == 0 || c->pids->find(pid) == c->pids->end()) return TRUE;
            if (!IsSafeActivatableMainWindow(hwnd)) return TRUE;
            if (IsIconic(hwnd)) {
                if (!c->bestIconic) c->bestIconic = hwnd;
            } else {
                c->bestVisible = hwnd;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));

    return ctx.bestVisible ? ctx.bestVisible : ctx.bestIconic;
}

bool CheckAppWokenUp(const BackgroundTrayApp& app, const std::unordered_set<DWORD>& pids, HWND& outHwnd) {
    if (HWND live = FindLiveVisibleWindowForApp(app, &pids)) {
        outHwnd = live;
        return true;
    }
    // 兼容无标题栏悬浮工具窗：只要前台窗口已经切换到该应用存活 PID 的任意可见窗口即视为唤醒成功
    if (HWND fg = GetForegroundWindow(); fg && IsWindowVisible(fg) && !IsIconic(fg)) {
        DWORD fgPid = 0;
        GetWindowThreadProcessId(fg, &fgPid);
        if (fgPid != 0 && pids.find(fgPid) != pids.end()) {
            outHwnd = fg;
            return true;
        }
    }
    return false;
}

bool WaitForAppWakeup(const BackgroundTrayApp& app, const std::unordered_set<DWORD>& pids, int maxMs,
                      HWND& outHwnd) {
    const ULONGLONG deadline = GetTickCount64() + static_cast<ULONGLONG>(std::max(0, maxMs));
    while (true) {
        if (CheckAppWokenUp(app, pids, outHwnd)) return true;
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline) return false;
        Sleep(static_cast<DWORD>(std::min<ULONGLONG>(20, deadline - now)));
    }
}

bool FindMatchingTaskbarTrayButton(const BackgroundTrayApp& app, NativeTrayButton& outBest) {
    HWND trayHost = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!trayHost) return false;
    std::vector<HWND> trayToolbars;
    if (HWND notify = FindWindowExW(trayHost, nullptr, L"TrayNotifyWnd", nullptr)) {
        CollectToolbarsDeep(notify, trayToolbars);
    } else {
        CollectToolbarsDeep(trayHost, trayToolbars);
    }
    std::vector<NativeTrayButton> trayButtons;
    for (HWND tb : trayToolbars) CollectToolbarTrayButtons(tb, trayButtons);
    return SelectBestMatchingButton(trayButtons, app, outBest);
}

bool FindMatchingOverflowTrayButton(const BackgroundTrayApp& app, NativeTrayButton& outBest, HWND& outHost) {
    std::vector<HWND> toolbars;
    if (HWND ov = FindWindowW(L"NotifyIconOverflowWindow", nullptr)) CollectToolbarsDeep(ov, toolbars);
    if (HWND xov = FindWindowW(L"TopLevelWindowForOverflowXamlIsland", nullptr)) {
        CollectToolbarsDeep(xov, toolbars);
    }
    std::vector<NativeTrayButton> buttons;
    for (HWND tb : toolbars) CollectToolbarTrayButtons(tb, buttons);
    NativeTrayButton best;
    if (!SelectBestMatchingButton(buttons, app, best)) return false;
    HWND owner = FindAncestorByClass(best.toolbar, L"NotifyIconOverflowWindow");
    if (!owner) owner = FindAncestorByClass(best.toolbar, L"TopLevelWindowForOverflowXamlIsland");
    if (!owner) return false;
    outBest = std::move(best);
    outHost = owner;
    return true;
}

void ActivateHiddenViaNativeTrayWorker(BackgroundTrayApp app, std::wstring fallbackTarget = L"",
                                       std::wstring fallbackArgs = L"") {
    struct Guard {
        ~Guard() { g_nativeMenuInFlight.store(false, std::memory_order_release); }
    } guard;

    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    struct ComGuard {
        bool ok = false;
        ~ComGuard() {
            if (ok) CoUninitialize();
        }
    } comGuard{SUCCEEDED(comHr)};

    const auto pids = CollectAppPids(app);

    auto finishWithWokenHwnd = [&](HWND woke, const wchar_t* method) {
        LOG(L"TrayBridge: activate via %s app=%s hwnd=%p", method, app.name.c_str(), woke);
        if (woke && IsWindow(woke)) {
            Launcher::ActivateWindow(woke);
        }
    };

    auto tryClickButtonChain = [&](const NativeTrayButton& btn, HWND overflowHost,
                                   const std::function<void()>& ensureOverflowReady,
                                   const wchar_t* scopeLabel) -> bool {
        HWND woke = nullptr;

        // 1. 先发送原生左键单击（适配微信 4.0 / QQ / Telegram / 飞书等单击或 Toggle 类应用，避免双击又关回托盘）
        SendDirectToolbarLeftClick(btn, false);
        if (WaitForAppWakeup(app, pids, 220, woke)) {
            finishWithWokenHwnd(woke, scopeLabel);
            return true;
        }

        // 2. 若 220ms 后未弹出窗口，说明可能是双击打开型应用（如 Steam / QQ音乐），补发原生左键双击
        if (ensureOverflowReady) ensureOverflowReady();
        SendDirectToolbarLeftClick(btn, true);
        if (WaitForAppWakeup(app, pids, 260, woke)) {
            finishWithWokenHwnd(woke, L"native-tray-dblclick");
            return true;
        }

        // 3. 若仍在溢出区打开状态，尝试 UIA Invoke（走 Explorer 无障碍官方激活路径）
        if (overflowHost && IsWindow(overflowHost)) {
            if (ensureOverflowReady) ensureOverflowReady();
            winrt::com_ptr<IUIAutomation> uia;
            if (SUCCEEDED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                                           IID_PPV_ARGS(uia.put()))) &&
                uia) {
                bool invoked = false;
                if (!app.tooltip.empty()) invoked = TryInvokeInHwnd(uia.get(), overflowHost, app.tooltip);
                if (!invoked && !app.name.empty()) invoked = TryInvokeInHwnd(uia.get(), overflowHost, app.name);
                if (invoked && WaitForAppWakeup(app, pids, 220, woke)) {
                    finishWithWokenHwnd(woke, L"overflow-uia-invoke");
                    return true;
                }
            }
        }

        // 4. 兜底向托盘图标注册的 ownerHwnd 发送标准 Shell_NotifyIcon 回调（兼容 v4 与 v3）
        if (btn.ownerHwnd && IsWindow(btn.ownerHwnd) && btn.callbackMessage >= WM_USER) {
            SendOwnerTrayLeftCallback(btn, true);
            if (WaitForAppWakeup(app, pids, 180, woke)) {
                finishWithWokenHwnd(woke, L"tray-callback-v4");
                return true;
            }
            SendOwnerTrayLeftCallback(btn, false);
            if (WaitForAppWakeup(app, pids, 180, woke)) {
                finishWithWokenHwnd(woke, L"tray-callback-v3");
                return true;
            }
        }
        return false;
    };

    // 阶段 1：目标图标就在主任务栏托盘（Shell_TrayWnd）上，零闪烁直发左键激活
    NativeTrayButton taskbarBtn;
    if (FindMatchingTaskbarTrayButton(app, taskbarBtn)) {
        if (!tryClickButtonChain(taskbarBtn, nullptr, nullptr, L"taskbar-tray-click")) {
            LOG(L"TrayBridge: taskbar tray icon clicked but no main window appeared app=%s (skip relaunch)",
                app.name.c_str());
        }
        return;
    }

    // 阶段 2：目标图标在 Win10 托盘溢出区（NotifyIconOverflowWindow），透明（alpha=1）静默展开并走原生左键激活
    HWND overflowHost = FindWindowW(L"NotifyIconOverflowWindow", nullptr);
    HWND xamlHost = FindWindowW(L"TopLevelWindowForOverflowXamlIsland", nullptr);
    HWND host = overflowHost ? overflowHost : xamlHost;
    bool matchedNativeButton = false;

    if (host && IsWindow(host)) {
        const bool wasVisible = IsWindowVisible(host) != FALSE;
        const LONG_PTR originalEx = GetWindowLongPtrW(host, GWL_EXSTYLE);
        const bool wasLayered = (originalEx & WS_EX_LAYERED) != 0;
        COLORREF originalKey = 0;
        BYTE originalAlpha = 255;
        DWORD originalFlags = 0;
        if (wasLayered) {
            GetLayeredWindowAttributes(host, &originalKey, &originalAlpha, &originalFlags);
        }
        RECT originalRect{};
        GetWindowRect(host, &originalRect);

        bool openedByUs = false;
        HWND toggleButton = nullptr;

        auto restoreOverflowHost = [&]() {
            if (!IsWindow(host)) return;
            if (openedByUs && IsWindowVisible(host)) {
                ShowWindow(host, SW_HIDE);
                if (IsWindow(toggleButton)) {
                    SendMessageW(toggleButton, BM_CLICK, 0, 0);
                    Sleep(10);
                    if (IsWindowVisible(host)) ShowWindow(host, SW_HIDE);
                }
            }
            SetWindowLongPtrW(host, GWL_EXSTYLE, originalEx);
            if (wasLayered) {
                SetLayeredWindowAttributes(host, originalKey, originalAlpha, originalFlags);
            }
            SetWindowPos(host, (originalEx & WS_EX_TOPMOST) ? HWND_TOPMOST : HWND_NOTOPMOST,
                         originalRect.left, originalRect.top, 0, 0,
                         SWP_NOSIZE | SWP_NOACTIVATE | (wasVisible ? SWP_SHOWWINDOW : 0));
        };

        if (!wasVisible && overflowHost) {
            toggleButton = FindOverflowToggleButton();
            if (toggleButton) {
                // 展开前先设为 alpha=1，杜绝任何一帧视觉闪现
                SetWindowLongPtrW(host, GWL_EXSTYLE, originalEx | WS_EX_LAYERED);
                SetLayeredWindowAttributes(host, 0, 1, LWA_ALPHA);
                SendMessageW(toggleButton, BM_CLICK, 0, 0);
                openedByUs = true;

                for (int i = 0; i < 32; ++i) {
                    std::vector<HWND> tbs;
                    CollectToolbarsDeep(host, tbs);
                    if (!tbs.empty()) break;
                    Sleep(5);
                }
                SetWindowLongPtrW(host, GWL_EXSTYLE, originalEx | WS_EX_LAYERED);
                SetLayeredWindowAttributes(host, 0, 1, LWA_ALPHA);
            }
        }

        NativeTrayButton matchBtn;
        HWND matchHost = nullptr;
        for (int attempt = 0; attempt < 20; ++attempt) {
            if (FindMatchingOverflowTrayButton(app, matchBtn, matchHost)) break;
            if (!openedByUs) break;
            Sleep(8);
        }

        if (matchHost && matchBtn.toolbar) {
            matchedNativeButton = true;
            auto ensureOverflowOpen = [&]() {
                if (!overflowHost || !IsWindow(host) || IsWindowVisible(host)) return;
                if (!toggleButton || !IsWindow(toggleButton)) toggleButton = FindOverflowToggleButton();
                if (!toggleButton) return;
                SetWindowLongPtrW(host, GWL_EXSTYLE, originalEx | WS_EX_LAYERED);
                SetLayeredWindowAttributes(host, 0, 1, LWA_ALPHA);
                SendMessageW(toggleButton, BM_CLICK, 0, 0);
                openedByUs = true;
                Sleep(15);
                SetWindowLongPtrW(host, GWL_EXSTYLE, originalEx | WS_EX_LAYERED);
                SetLayeredWindowAttributes(host, 0, 1, LWA_ALPHA);
            };
            const bool woken =
                tryClickButtonChain(matchBtn, matchHost, ensureOverflowOpen, L"overflow-tray-click");
            restoreOverflowHost();
            if (!woken) {
                LOG(L"TrayBridge: overflow tray icon clicked but no main window appeared app=%s (skip relaunch)",
                    app.name.c_str());
            }
            return;
        }
        restoreOverflowHost();
    }

    // 阶段 3：仅在主任务栏与溢出区均未找到原生托盘按钮（例如 Win11 XAML 托盘）时，尝试 UIA Invoke
    if (!matchedNativeButton) {
        if ((!app.tooltip.empty() && TrayBridge::InvokeTrayIcon(app.tooltip)) ||
            (!app.name.empty() && TrayBridge::InvokeTrayIcon(app.name))) {
            HWND woke = nullptr;
            if (WaitForAppWakeup(app, pids, 260, woke)) {
                finishWithWokenHwnd(woke, L"uia-invoke");
                return;
            }
            LOG(L"TrayBridge: activate via UIA invoke app=%s", app.name.c_str());
            return;
        }

        // 只有在完全找不到该应用的任何托盘图标（例如进程已退出或无托盘图标的后台进程）时，才最后兜底启动；
        // 避免对已登录且藏在托盘中的微信等软件误启动出未登录新实例！
        const std::wstring launchTarget = !fallbackTarget.empty() ? fallbackTarget : app.exePath;
        if (!launchTarget.empty()) {
            LOG(L"TrayBridge: no native tray button found (running=%d), fallback launch app=%s target=%s",
                pids.empty() ? 0 : 1, app.name.c_str(), launchTarget.c_str());
            Launcher::Launch(launchTarget, fallbackArgs);
        }
    }
}

}  // namespace

IconBitmap TrayBridge::MakeMonochromeMenuIcon(const IconBitmap& src, bool pureWhite) {
    if (src.Empty() || src.width <= 0 || src.height <= 0) return {};

    const int w = src.width;
    const int h = src.height;
    const size_t total = static_cast<size_t>(w) * h;

    // 统计非透明像素占比，区分「透明底图形图标」与「实心圆角方块底图标（如微信/WorkBuddy）」
    size_t opaqueCount = 0;
    double borderR = 0.0, borderG = 0.0, borderB = 0.0;
    size_t borderSamples = 0;

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4;
            const uint8_t a = src.bgra[idx + 3];
            if (a > 40) {
                ++opaqueCount;
                const float nx = std::fabs((x + 0.5f) / w - 0.5f) * 2.0f;
                const float ny = std::fabs((y + 0.5f) / h - 0.5f) * 2.0f;
                const float edgeDist = std::max(nx, ny);
                if (edgeDist >= 0.62f && edgeDist <= 0.84f && a > 180) {
                    const float invA = 255.0f / static_cast<float>(a);
                    borderB += src.bgra[idx + 0] * invA;
                    borderG += src.bgra[idx + 1] * invA;
                    borderR += src.bgra[idx + 2] * invA;
                    ++borderSamples;
                }
            }
        }
    }

    const float coverage = static_cast<float>(opaqueCount) / static_cast<float>(total);
    const bool solidPlateIcon = (coverage > 0.64f && borderSamples > 8);
    const float bgR = solidPlateIcon ? static_cast<float>(borderR / borderSamples) : 0.0f;
    const float bgG = solidPlateIcon ? static_cast<float>(borderG / borderSamples) : 0.0f;
    const float bgB = solidPlateIcon ? static_cast<float>(borderB / borderSamples) : 0.0f;

    const uint8_t fgR = pureWhite ? 250 : 24;
    const uint8_t fgG = pureWhite ? 251 : 25;
    const uint8_t fgB = pureWhite ? 255 : 30;

    IconBitmap out;
    out.width = w;
    out.height = h;
    out.bgra.resize(total * 4, 0);

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4;
            const uint8_t a = src.bgra[idx + 3];
            if (a < 12) continue;

            float maskAlpha = 0.0f;
            if (!solidPlateIcon) {
                // 透明底图形图标：直接保留抗锯齿边缘轮廓，映射为纯白/深炭单色图标
                maskAlpha = (static_cast<float>(a) / 255.0f) * 0.96f;
            } else {
                // 实心色块底图标：提取前景图形色差 + 精致圆角线框，呈现原生 macOS 镂空剪影质感
                const float invA = 255.0f / static_cast<float>(std::max<uint8_t>(a, 1));
                const float r = src.bgra[idx + 2] * invA;
                const float g = src.bgra[idx + 1] * invA;
                const float b = src.bgra[idx + 0] * invA;
                const float colorDist =
                    std::sqrt((r - bgR) * (r - bgR) + (g - bgG) * (g - bgG) + (b - bgB) * (b - bgB)) /
                    255.0f;

                // 检测是否是外边缘轮廓（保留 1.5px 纤细超椭圆外框）
                bool isRim = false;
                if (x > 1 && x + 2 < w && y > 1 && y + 2 < h && a > 140) {
                    const uint8_t aL = src.bgra[(static_cast<size_t>(y) * w + (x - 2)) * 4 + 3];
                    const uint8_t aR = src.bgra[(static_cast<size_t>(y) * w + (x + 2)) * 4 + 3];
                    const uint8_t aU = src.bgra[(static_cast<size_t>(y - 2) * w + x) * 4 + 3];
                    const uint8_t aD = src.bgra[(static_cast<size_t>(y + 2) * w + x) * 4 + 3];
                    if (aL < 60 || aR < 60 || aU < 60 || aD < 60) isRim = true;
                }

                const float glyphAlpha = mathx::Clamp((colorDist - 0.14f) * 2.6f, 0.0f, 1.0f);
                maskAlpha = isRim ? std::max(glyphAlpha, 0.78f * (a / 255.0f))
                                  : (glyphAlpha * (a / 255.0f));
            }

            const uint8_t outA = static_cast<uint8_t>(std::lround(mathx::Clamp(maskAlpha, 0.0f, 1.0f) * 255.0f));
            if (outA == 0) continue;
            // 预乘 Alpha (PBGRA)
            out.bgra[idx + 0] = static_cast<uint8_t>((static_cast<int>(fgB) * outA) / 255);
            out.bgra[idx + 1] = static_cast<uint8_t>((static_cast<int>(fgG) * outA) / 255);
            out.bgra[idx + 2] = static_cast<uint8_t>((static_cast<int>(fgR) * outA) / 255);
            out.bgra[idx + 3] = outA;
        }
    }
    return out;
}

std::vector<BackgroundTrayApp> TrayBridge::EnumerateBackgroundApps(size_t maxCount) {
    // 1. 先读取已缓存的系统托盘注册表白名单，仅对白名单内进程名调用 OpenProcess，
    //    省去对系统里 200+ 无关进程/子进程发起冗余内核查询。
    const auto registeredList = CollectRegisteredTrayPaths();
    if (registeredList.empty()) return {};

    std::unordered_set<std::wstring> wantedNames;
    wantedNames.reserve(registeredList.size());
    for (const auto& registered : registeredList) {
        if (registered.path.empty()) continue;
        const std::wstring fn =
            AppResolver::NormalizeLower(std::filesystem::path(registered.path).filename().wstring());
        if (!fn.empty() && !IsSystemNoiseProcess(fn)) {
            wantedNames.insert(fn);
        }
    }
    if (wantedNames.empty()) return {};

    // 2. 采集匹配白名单的存活进程快照（记录同一可执行文件的全部 PID，适配多进程应用如微信/QQ/Electron）
    struct ProcInfo {
        DWORD pid = 0;
        std::vector<DWORD> allPids;
        std::wstring exePath;
    };
    std::unordered_map<std::wstring, ProcInfo> runningByPath;
    std::unordered_map<std::wstring, ProcInfo*> runningByName;
    std::unordered_set<DWORD> matchedPids;

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                if (pe.th32ProcessID <= 4) continue;
                const std::wstring nameLower = AppResolver::NormalizeLower(pe.szExeFile);
                if (wantedNames.find(nameLower) == wantedNames.end()) continue;

                std::wstring fullPath;
                if (HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID)) {
                    wchar_t buf[MAX_PATH * 2]{};
                    DWORD sz = ARRAYSIZE(buf);
                    if (QueryFullProcessImageNameW(hp, 0, buf, &sz)) fullPath = buf;
                    CloseHandle(hp);
                }
                if (!fullPath.empty()) {
                    const std::wstring pathLower = AppResolver::NormalizeLower(fullPath);
                    if (pathLower.find(L"\\windows\\system32\\") != std::wstring::npos ||
                        pathLower.find(L"\\windows\\systemapps\\") != std::wstring::npos ||
                        pathLower.find(L"\\windows\\immersivecontrolpanel\\") != std::wstring::npos) {
                        continue;
                    }
                    auto& info = runningByPath[pathLower];
                    if (info.pid == 0) {
                        info.pid = pe.th32ProcessID;
                        info.exePath = fullPath;
                    }
                    info.allPids.push_back(pe.th32ProcessID);
                    matchedPids.insert(pe.th32ProcessID);
                    runningByName.emplace(nameLower, &info);
                }
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }

    if (matchedPids.empty()) return {};

    // 3. 仅对已命中白名单的 PID 采集真实可见/最小化主窗口（先按 PID 过滤，零无关窗口 DWM ALPC 查询）
    struct MainHwndCtx {
        const std::unordered_set<DWORD>* matchedPids = nullptr;
        std::unordered_map<DWORD, HWND> pidToMainHwnd;
    } hwCtx{&matchedPids, {}};

    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            auto* ctx = reinterpret_cast<MainHwndCtx*>(lp);
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (pid == 0 || ctx->matchedPids->find(pid) == ctx->matchedPids->end()) return TRUE;
            if (!IsSafeActivatableMainWindow(hwnd)) return TRUE;
            auto it = ctx->pidToMainHwnd.find(pid);
            if (it == ctx->pidToMainHwnd.end() || (IsIconic(it->second) && !IsIconic(hwnd))) {
                ctx->pidToMainHwnd[pid] = hwnd;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&hwCtx));

    // 4. 交叉比对系统登记的托盘应用注册表，锁定所有真实注册了系统托盘的后台运行应用。
    std::vector<BackgroundTrayApp> result;
    std::unordered_set<std::wstring> seenPaths;

    for (const auto& registered : registeredList) {
        const std::wstring& normExe = registered.path;
        if (normExe.empty()) continue;
        const std::wstring normLower = AppResolver::NormalizeLower(normExe);
        const std::wstring fileNameLower =
            AppResolver::NormalizeLower(std::filesystem::path(normExe).filename().wstring());
        if (IsSystemNoiseProcess(fileNameLower)) continue;

        const ProcInfo* piPtr = nullptr;
        if (auto itPath = runningByPath.find(normLower); itPath != runningByPath.end()) {
            piPtr = &itPath->second;
        } else if (auto itName = runningByName.find(fileNameLower); itName != runningByName.end()) {
            piPtr = itName->second;
        }
        if (!piPtr) continue;

        const ProcInfo& pi = *piPtr;
        const std::wstring key = AppResolver::NormalizeLower(pi.exePath);
        if (!seenPaths.insert(key).second) continue;

        BackgroundTrayApp app;
        app.exePath = pi.exePath;
        app.pid = pi.pid;
        app.tooltip = registered.tooltip;
        app.pinKey = ComputeTrayPinKey(pi.exePath);
        app.name = CleanTrayFriendlyName(pi.exePath, registered.tooltip);
        for (DWORD p : pi.allPids) {
            if (auto hwIt = hwCtx.pidToMainHwnd.find(p); hwIt != hwCtx.pidToMainHwnd.end()) {
                app.mainHwnd = hwIt->second;
                app.pid = p;
                if (!IsIconic(app.mainHwnd)) break;
            }
        }

        {
            std::lock_guard<std::mutex> lock(g_iconCacheMutex);
            auto cIt = g_bgIconCache.find(key);
            if (cIt == g_bgIconCache.end()) {
                CachedBgIcon ci;
                ci.color = IconExtractor::Extract(pi.exePath, 64);
                cIt = g_bgIconCache.emplace(key, std::move(ci)).first;
            }
            // 菜单栏与托盘抽屉统一使用原始高清彩色图标，跳过无用的两张单色图计算与每 9 秒 ~400KB 深拷贝
            app.colorIcon = cIt->second.color;
        }

        result.push_back(std::move(app));
        if (result.size() >= maxCount) break;
    }

    std::sort(result.begin(), result.end(),
              [](const BackgroundTrayApp& a, const BackgroundTrayApp& b) { return a.name < b.name; });
    return result;
}

bool TrayBridge::ActivateOrLaunchBackgroundApp(const BackgroundTrayApp& app) {
    // 1. 优先实时查找该应用所有存活 PID 下已可见或最小化的真实主窗口，直接安全激活（<1ms）
    HWND liveHwnd = FindLiveVisibleWindowForApp(app);
    if (!liveHwnd && IsSafeActivatableMainWindow(app.mainHwnd)) {
        liveHwnd = app.mainHwnd;
    }
    if (liveHwnd) {
        LOG(L"TrayBridge: activate visible/iconic app=%s hwnd=%p", app.name.c_str(), liveHwnd);
        return Launcher::ActivateWindow(liveHwnd);
    }

    // 2. 应用已隐藏到托盘（无可见/最小化窗口）：
    //    在后台线程走 Explorer 原生托盘左键单击（按需双击/UIA/标准托盘回调）唤起原运行实例；
    //    彻底避免：
    //    (a) 强显隐藏窗口引发应用无响应
    //    (b) 盲目重新运行 exe 把已登录的微信等软件拉起一个新的未登录实例
    if (!TryAcquireNativeTrayOp()) return true;

    BackgroundTrayApp appCopy;
    appCopy.name = app.name;
    appCopy.pinKey = app.pinKey;
    appCopy.tooltip = app.tooltip;
    appCopy.exePath = app.exePath;
    appCopy.pid = app.pid;
    appCopy.mainHwnd = app.mainHwnd;

    try {
        std::thread([appCopy = std::move(appCopy)]() mutable {
            ActivateHiddenViaNativeTrayWorker(std::move(appCopy));
        }).detach();
        return true;
    } catch (...) {
        g_nativeMenuInFlight.store(false, std::memory_order_release);
        if (!app.exePath.empty()) {
            Launcher::LaunchAsync(app.exePath);
            return true;
        }
    }
    return false;
}

void TrayBridge::ActivateRunningTrayOrLaunchAsync(const std::wstring& resolvedExePath,
                                                  const std::wstring& displayName,
                                                  const std::wstring& fallbackTarget,
                                                  const std::wstring& fallbackArgs) {
    const std::wstring exeLower = AppResolver::NormalizeLower(resolvedExePath);
    const std::wstring fileNameLower =
        exeLower.empty() ? L"" : AppResolver::NormalizeLower(std::filesystem::path(exeLower).filename().wstring());

    // 资源管理器（访达）、UWP shell: URI 或非可执行文件直接走常规启动，不走托盘探测
    if (exeLower.empty() || fileNameLower == L"explorer.exe" ||
        _wcsnicmp(fallbackTarget.c_str(), L"shell:", 6) == 0) {
        Launcher::LaunchAsync(fallbackTarget, fallbackArgs);
        return;
    }

    BackgroundTrayApp probe;
    probe.name = displayName;
    probe.exePath = resolvedExePath;
    const auto pids = CollectAppPids(probe);
    if (pids.empty()) {
        Launcher::LaunchAsync(fallbackTarget, fallbackArgs);
        return;
    }

    // 进程确实存活：若其实已有可见/最小化窗口（WindowTracker 尚未刷新），直接置顶激活
    if (HWND live = FindLiveVisibleWindowForApp(probe, &pids)) {
        LOG(L"TrayBridge: dock click activated live hwnd=%p app=%s", live, displayName.c_str());
        Launcher::ActivateWindow(live);
        return;
    }

    probe.pid = *pids.begin();
    if (!TryAcquireNativeTrayOp()) return;

    try {
        std::thread([probe = std::move(probe), fallbackTarget, fallbackArgs]() mutable {
            ActivateHiddenViaNativeTrayWorker(std::move(probe), std::move(fallbackTarget),
                                              std::move(fallbackArgs));
        }).detach();
    } catch (...) {
        g_nativeMenuInFlight.store(false, std::memory_order_release);
        Launcher::LaunchAsync(fallbackTarget, fallbackArgs);
    }
}

std::vector<TrayIconEntry> TrayBridge::EnumerateTrayIcons() {
    std::vector<TrayIconEntry> out;
    winrt::com_ptr<IUIAutomation> uia;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(uia.put()))) ||
        !uia) {
        return out;
    }

    if (HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr)) {
        if (HWND notify = FindWindowExW(tray, nullptr, L"TrayNotifyWnd", nullptr)) {
            CollectFromHwnd(uia.get(), notify, false, out);
        } else {
            CollectFromHwnd(uia.get(), tray, false, out);
        }
    }
    if (HWND overflow = FindWindowW(L"NotifyIconOverflowWindow", nullptr)) {
        CollectFromHwnd(uia.get(), overflow, true, out);
    }
    if (HWND topOverflow = FindWindowW(L"TopLevelWindowForOverflowXamlIsland", nullptr)) {
        CollectFromHwnd(uia.get(), topOverflow, true, out);
    }
    return out;
}

bool TrayBridge::InvokeTrayIcon(const std::wstring& name) {
    if (name.empty()) return false;
    winrt::com_ptr<IUIAutomation> uia;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(uia.put()))) ||
        !uia) {
        return false;
    }

    if (HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr)) {
        if (HWND notify = FindWindowExW(tray, nullptr, L"TrayNotifyWnd", nullptr)) {
            if (TryInvokeInHwnd(uia.get(), notify, name)) return true;
        }
        if (TryInvokeInHwnd(uia.get(), tray, name)) return true;
    }
    if (HWND overflow = FindWindowW(L"NotifyIconOverflowWindow", nullptr)) {
        if (TryInvokeInHwnd(uia.get(), overflow, name)) return true;
    }
    if (HWND topOverflow = FindWindowW(L"TopLevelWindowForOverflowXamlIsland", nullptr)) {
        if (TryInvokeInHwnd(uia.get(), topOverflow, name)) return true;
    }
    return false;
}

bool TrayBridge::ShowNativeTrayMenu(const BackgroundTrayApp& app, int screenX, int screenY) {
    HWND overflowHost = FindWindowW(L"NotifyIconOverflowWindow", nullptr);
    HWND xamlHost = FindWindowW(L"TopLevelWindowForOverflowXamlIsland", nullptr);
    HWND trayHost = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!overflowHost && !xamlHost && !trayHost) return false;

    // 1. 优先直接向托盘图标 ownerHwnd 投递符合其 uVersion (0/3/4) 的原生右键回调：
    //    - 零闪烁、不展开/翻转 Explorer 溢出面板 ^ 开关状态
    //    - 不受隐藏/禁用的 Shell_TrayWnd（如 0x0 提升区工具栏）影响
    //    - 不与后台托盘唤醒线程争夺溢出面板锁，消除连点或并发时的右键无反应
    {
        std::vector<HWND> allToolbars;
        if (trayHost) {
            if (HWND notify = FindWindowExW(trayHost, nullptr, L"TrayNotifyWnd", nullptr)) {
                CollectToolbarsDeep(notify, allToolbars);
            } else {
                CollectToolbarsDeep(trayHost, allToolbars);
            }
        }
        if (overflowHost) CollectToolbarsDeep(overflowHost, allToolbars);
        if (xamlHost) CollectToolbarsDeep(xamlHost, allToolbars);

        std::vector<NativeTrayButton> allButtons;
        for (HWND tb : allToolbars) CollectToolbarTrayButtons(tb, allButtons);
        NativeTrayButton directMatch;
        if (SelectBestMatchingButton(allButtons, app, directMatch, false)) {
            const bool canDirectCallback =
                directMatch.ownerHwnd && IsWindow(directMatch.ownerHwnd) &&
                directMatch.callbackMessage >= WM_USER && directMatch.hasVersion &&
                (directMatch.uVersion == 0 || directMatch.uVersion == 3 || directMatch.uVersion == 4) &&
                !(directMatch.uVersion == 4 && directMatch.uID > 0xFFFFu);
            if (canDirectCallback) {
                const bool inWin10Overflow =
                    overflowHost &&
                    FindAncestorByClass(directMatch.toolbar, L"NotifyIconOverflowWindow") == overflowHost;
                const bool rectReady = CanQueryTrayIconRect(directMatch);
                if (!inWin10Overflow || IsWindowVisible(overflowHost) || rectReady) {
                    if (SendOwnerTrayRightCallback(directMatch, screenX, screenY)) {
                        LOG(L"TrayBridge: native menu owner callback app=%s owner=%p uID=0x%X ver=%u cb=0x%X "
                            L"tb=%p rectReady=%d target=%d,%d",
                            app.name.c_str(), directMatch.ownerHwnd, directMatch.uID, directMatch.uVersion,
                            directMatch.callbackMessage, directMatch.toolbar, rectReady ? 1 : 0, screenX,
                            screenY);
                        return true;
                    }
                } else {
                    // Win10 溢出区关闭时 Shell_NotifyIconGetRect 会返回 E_FAIL；
                    // Rust/Tauri tray-icon（如 Clash Verge）等库在回调入口若拿不到 rect 会直接 return 0。
                    // 先在 alpha=1 + WS_EX_TRANSPARENT（零闪烁、穿透点击、不抢焦点）下短暂展开溢出区，
                    // 再向 ownerHwnd 投递原生右键回调，等菜单出现后立刻收起溢出区。
                    if (directMatch.ownerPid != 0) AllowSetForegroundWindow(directMatch.ownerPid);
                    if (!TryAcquireNativeTrayOp()) return false;
                    auto releaseInFlight = []() {
                        g_nativeMenuInFlight.store(false, std::memory_order_release);
                    };

                    const HWND host = overflowHost;
                    const bool wasVisible = IsWindowVisible(host) != FALSE;
                    const LONG_PTR originalEx = GetWindowLongPtrW(host, GWL_EXSTYLE);
                    const bool wasLayered = (originalEx & WS_EX_LAYERED) != 0;
                    COLORREF originalKey = 0;
                    BYTE originalAlpha = 255;
                    DWORD originalFlags = 0;
                    if (wasLayered) {
                        GetLayeredWindowAttributes(host, &originalKey, &originalAlpha, &originalFlags);
                    }
                    RECT originalRect{};
                    GetWindowRect(host, &originalRect);
                    HWND toggleButton = wasVisible ? nullptr : FindOverflowToggleButton();
                    const std::wstring appName = app.name;
                    const DWORD ownerTid = GetWindowThreadProcessId(directMatch.ownerHwnd, nullptr);
                    const HWND origFg = GetForegroundWindow();
                    std::unordered_set<HWND> initialVisible;
                    CollectVisibleTopLevelWindowsForPid(directMatch.ownerPid, initialVisible);

                    try {
                        std::thread([host, toggleButton, directMatch, appName, screenX, screenY, originalEx,
                                     originalRect, wasVisible, wasLayered, originalKey, originalAlpha,
                                     originalFlags, ownerTid, origFg,
                                     initialVisible = std::move(initialVisible)]() mutable {
                            struct Guard {
                                ~Guard() { g_nativeMenuInFlight.store(false, std::memory_order_release); }
                            } guard;

                            bool openedByUs = false;
                            if (!wasVisible && toggleButton && IsWindow(toggleButton) && IsWindow(host)) {
                                SetWindowLongPtrW(host, GWL_EXSTYLE,
                                                  originalEx | WS_EX_LAYERED | WS_EX_TRANSPARENT);
                                SetLayeredWindowAttributes(host, 0, 1, LWA_ALPHA);
                                SendMessageW(toggleButton, BM_CLICK, 0, 0);
                                openedByUs = true;

                                for (int i = 0; i < 32; ++i) {
                                    if (IsWindowVisible(host)) {
                                        std::vector<HWND> tbs;
                                        CollectToolbarsDeep(host, tbs);
                                        if (!tbs.empty()) break;
                                    }
                                    Sleep(5);
                                }
                                if (IsWindow(host)) {
                                    SetWindowLongPtrW(host, GWL_EXSTYLE,
                                                      originalEx | WS_EX_LAYERED | WS_EX_TRANSPARENT);
                                    SetLayeredWindowAttributes(host, 0, 1, LWA_ALPHA);
                                }
                            }

                            RECT iconRect{};
                            bool rectNowReady = QueryTrayIconRect(directMatch, iconRect);
                            for (int i = 0; !rectNowReady && i < 6; ++i) {
                                Sleep(10);
                                rectNowReady = QueryTrayIconRect(directMatch, iconRect);
                            }

                            bool movedOverflow = false;
                            if (openedByUs && rectNowReady && IsWindow(host) &&
                                iconRect.right > iconRect.left && iconRect.bottom > iconRect.top) {
                                // Qt6 等应用会优先用 Shell_NotifyIconGetRect() 锚定菜单；
                                // 隐身溢出面板默认位于 (0,28)，若不先平移到目标锚点会让菜单出现在屏幕左侧。
                                RECT curOvfRect{};
                                if (GetWindowRect(host, &curOvfRect)) {
                                    const int iconCx = (iconRect.left + iconRect.right) / 2;
                                    const int iconCy = (iconRect.top + iconRect.bottom) / 2;
                                    if (std::abs(screenX - iconCx) > 2 || std::abs(screenY - iconCy) > 2) {
                                        const int targetLeft = curOvfRect.left + (screenX - iconCx);
                                        const int targetTop = curOvfRect.top + (screenY - iconCy);
                                        if (SetWindowPos(host, nullptr, targetLeft, targetTop, 0, 0,
                                                         SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER)) {
                                            movedOverflow = true;
                                            int lastCx = iconCx;
                                            int lastCy = iconCy;
                                            for (int i = 0; i < 4; ++i) {
                                                Sleep(10);
                                                RECT movedRect{};
                                                if (!QueryTrayIconRect(directMatch, movedRect)) break;
                                                iconRect = movedRect;
                                                const int newCx = (movedRect.left + movedRect.right) / 2;
                                                const int newCy = (movedRect.top + movedRect.bottom) / 2;
                                                if (std::abs(screenX - newCx) <= 2 &&
                                                    std::abs(screenY - newCy) <= 2) {
                                                    break;
                                                }
                                                if (i >= 1 && newCx == lastCx && newCy == lastCy) break;
                                                lastCx = newCx;
                                                lastCy = newCy;
                                            }
                                        }
                                    }
                                }
                            }

                            const bool posted = SendOwnerTrayRightCallback(directMatch, screenX, screenY);
                            bool menuObserved = false;
                            if (posted) {
                                menuObserved = WaitForOwnerMenuObserved(directMatch.ownerPid, ownerTid,
                                                                        origFg, initialVisible, 320);
                            }

                            if (IsWindow(host)) {
                                if (openedByUs && IsWindowVisible(host)) {
                                    if (IsWindow(toggleButton)) {
                                        SendMessageW(toggleButton, BM_CLICK, 0, 0);
                                        Sleep(10);
                                    }
                                    if (IsWindowVisible(host)) ShowWindow(host, SW_HIDE);
                                }
                                SetWindowLongPtrW(host, GWL_EXSTYLE, originalEx);
                                if (wasLayered) {
                                    SetLayeredWindowAttributes(host, originalKey, originalAlpha,
                                                               originalFlags);
                                }
                                SetWindowPos(host, (originalEx & WS_EX_TOPMOST) ? HWND_TOPMOST : HWND_NOTOPMOST,
                                             originalRect.left, originalRect.top, 0, 0,
                                             SWP_NOSIZE | SWP_NOACTIVATE | (wasVisible ? SWP_SHOWWINDOW : 0));
                            }

                            LOG(L"TrayBridge: native menu owner callback (ovf) app=%s owner=%p uID=0x%X "
                                L"ver=%u cb=0x%X tb=%p rectReady=%d moved=%d icon=%ld,%ld posted=%d "
                                L"menuObserved=%d opened=%d target=%d,%d",
                                appName.c_str(), directMatch.ownerHwnd, directMatch.uID, directMatch.uVersion,
                                directMatch.callbackMessage, directMatch.toolbar, rectNowReady ? 1 : 0,
                                movedOverflow ? 1 : 0, (iconRect.left + iconRect.right) / 2,
                                (iconRect.top + iconRect.bottom) / 2, posted ? 1 : 0,
                                menuObserved ? 1 : 0, openedByUs ? 1 : 0, screenX, screenY);
                        }).detach();
                        return true;
                    } catch (...) {
                        releaseInFlight();
                    }
                }
            }
        }
    }

    // 2. 兜底路径（版本字段未知、UIPI 拦截 PostMessageW 或仅存在 XAML 溢出图标）：
    //    严格互斥访问 NotifyIconOverflowWindow，绝不允许两个工作线程同时改写窗口样式/位置。
    if (!TryAcquireNativeTrayOp()) return false;
    auto releaseInFlight = []() {
        g_nativeMenuInFlight.store(false, std::memory_order_release);
    };

    // 主任务栏图标仍可直发 ToolbarWindow32 右键消息（若 owner 回调未命中）。
    if (trayHost) {
        std::vector<HWND> trayToolbars;
        if (HWND notify = FindWindowExW(trayHost, nullptr, L"TrayNotifyWnd", nullptr)) {
            CollectToolbarsDeep(notify, trayToolbars);
        } else {
            CollectToolbarsDeep(trayHost, trayToolbars);
        }
        std::vector<NativeTrayButton> trayButtons;
        for (HWND tb : trayToolbars) CollectToolbarTrayButtons(tb, trayButtons);
        NativeTrayButton trayMatch;
        if (SelectBestMatchingButton(trayButtons, app, trayMatch, true)) {
            LOG(L"TrayBridge: native menu direct taskbar app=%s toolbar=%p target=%d,%d",
                app.name.c_str(), trayMatch.toolbar, screenX, screenY);
            SendDirectToolbarRightClick(trayMatch);
            releaseInFlight();
            return true;
        }
    }

    if (!overflowHost && !xamlHost) {
        releaseInFlight();
        return false;
    }

    HWND host = overflowHost ? overflowHost : xamlHost;
    const bool wasVisible = IsWindowVisible(host) != FALSE;
    const LONG_PTR originalEx = GetWindowLongPtrW(host, GWL_EXSTYLE);
    const bool wasLayered = (originalEx & WS_EX_LAYERED) != 0;
    COLORREF originalKey = 0;
    BYTE originalAlpha = 255;
    DWORD originalFlags = 0;
    if (wasLayered) {
        GetLayeredWindowAttributes(host, &originalKey, &originalAlpha, &originalFlags);
    }
    RECT originalRect{};
    GetWindowRect(host, &originalRect);

    // 2. Windows 10 溢出面板在被 ^ 按钮打开前无图标布局，先触发 ^ 按钮并高频（5ms）探测工具栏就绪
    bool openedByUs = false;
    HWND toggleButton = nullptr;
    if (!wasVisible) {
        toggleButton = FindOverflowToggleButton();
        if (!toggleButton || !overflowHost) {
            releaseInFlight();
            return false;
        }
        SendMessageW(toggleButton, BM_CLICK, 0, 0);
        openedByUs = true;

        for (int i = 0; i < 32; ++i) {
            std::vector<HWND> tbs;
            CollectToolbarsDeep(host, tbs);
            if (!tbs.empty()) break;
            Sleep(5);
        }
    }

    // 工具栏就绪后立刻透明化（alpha=1 保持可点击命中，零视觉闪现）
    SetWindowLongPtrW(host, GWL_EXSTYLE, originalEx | WS_EX_LAYERED);
    SetLayeredWindowAttributes(host, 0, 1, LWA_ALPHA);

    auto findOverflowMatch = [&](NativeTrayButton& outButton, HWND& outHost) -> bool {
        std::vector<HWND> toolbars;
        if (HWND ov = FindWindowW(L"NotifyIconOverflowWindow", nullptr)) CollectToolbarsDeep(ov, toolbars);
        if (HWND xov = FindWindowW(L"TopLevelWindowForOverflowXamlIsland", nullptr)) {
            CollectToolbarsDeep(xov, toolbars);
        }
        std::vector<NativeTrayButton> buttons;
        for (HWND tb : toolbars) CollectToolbarTrayButtons(tb, buttons);
        NativeTrayButton best;
        if (!SelectBestMatchingButton(buttons, app, best)) return false;
        HWND owner = FindAncestorByClass(best.toolbar, L"NotifyIconOverflowWindow");
        if (!owner) owner = FindAncestorByClass(best.toolbar, L"TopLevelWindowForOverflowXamlIsland");
        if (!owner) return false;
        outButton = std::move(best);
        outHost = owner;
        return true;
    };

    NativeTrayButton matchButton;
    HWND matchHost = nullptr;
    for (int attempt = 0; attempt < 20; ++attempt) {
        if (findOverflowMatch(matchButton, matchHost)) break;
        if (!openedByUs) break;
        Sleep(8);
    }

    if (!matchHost || !matchButton.toolbar) {
        if (openedByUs && IsWindow(host) && IsWindowVisible(host) && IsWindow(toggleButton)) {
            SendMessageW(toggleButton, BM_CLICK, 0, 0);
            Sleep(10);
            if (IsWindowVisible(host)) ShowWindow(host, SW_HIDE);
        }
        if (IsWindow(host)) {
            SetWindowLongPtrW(host, GWL_EXSTYLE, originalEx);
            if (wasLayered) {
                SetLayeredWindowAttributes(host, originalKey, originalAlpha, originalFlags);
            }
            SetWindowPos(host, (originalEx & WS_EX_TOPMOST) ? HWND_TOPMOST : HWND_NOTOPMOST,
                         originalRect.left, originalRect.top, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
        }
        releaseInFlight();
        return false;
    }
    host = matchHost;

    const HWND matchToolbar = matchButton.toolbar;
    POINT iconCenter{(matchButton.clientRect.left + matchButton.clientRect.right) / 2,
                     (matchButton.clientRect.top + matchButton.clientRect.bottom) / 2};
    MapWindowPoints(matchToolbar, nullptr, &iconCenter, 1);
    BackgroundTrayApp appRef;
    appRef.name = app.name;
    appRef.pinKey = app.pinKey;
    appRef.tooltip = app.tooltip;
    appRef.exePath = app.exePath;
    appRef.pid = app.pid;
    LOG(L"TrayBridge: native menu app=%s toolbar=%p host=%p opened=%d icon=%d,%d target=%d,%d",
        app.name.c_str(), matchToolbar, host, openedByUs ? 1 : 0, iconCenter.x, iconCenter.y, screenX,
        screenY);

    try {
        std::thread([host, matchToolbar, matchButton, appRef, iconCenter, screenX, screenY, originalEx,
                     originalRect, wasVisible, wasLayered, originalKey, originalAlpha, originalFlags,
                     openedByUs, toggleButton]() {
            struct Guard {
                ~Guard() { g_nativeMenuInFlight.store(false, std::memory_order_release); }
            } guard;

            // 仅查询已锁定的 matchToolbar，省去重复枚举全桌面窗口树
            auto queryIconScreenRect = [&](RECT& out, NativeTrayButton& outBtn) -> bool {
                std::vector<NativeTrayButton> buttons;
                CollectToolbarTrayButtons(matchToolbar, buttons);
                if (!SelectBestMatchingButton(buttons, appRef, outBtn)) return false;
                POINT tl{outBtn.clientRect.left, outBtn.clientRect.top};
                POINT br{outBtn.clientRect.right, outBtn.clientRect.bottom};
                MapWindowPoints(outBtn.toolbar, nullptr, &tl, 1);
                MapWindowPoints(outBtn.toolbar, nullptr, &br, 1);
                out = RECT{tl.x, tl.y, br.x, br.y};
                return true;
            };

            auto checkHitHost = [&](wchar_t (&hitCls)[64]) -> bool {
                hitCls[0] = L'\0';
                POINT clickPt{screenX, screenY};
                HWND hitWnd = WindowFromPoint(clickPt);
                if (!hitWnd) return false;
                GetClassNameW(hitWnd, hitCls, ARRAYSIZE(hitCls));
                return _wcsicmp(hitCls, L"ToolbarWindow32") == 0 ||
                       FindAncestorByClass(hitWnd, L"NotifyIconOverflowWindow") == host ||
                       FindAncestorByClass(hitWnd, L"TopLevelWindowForOverflowXamlIsland") == host;
            };

            SetWindowLongPtrW(host, GWL_EXSTYLE, originalEx | WS_EX_LAYERED);
            SetLayeredWindowAttributes(host, 0, 1, LWA_ALPHA);

            RECT curRect{};
            GetWindowRect(host, &curRect);
            const int winW = static_cast<int>(std::max<LONG>(1, curRect.right - curRect.left));
            const int winH = static_cast<int>(std::max<LONG>(1, curRect.bottom - curRect.top));

            int targetLeft = curRect.left + (screenX - iconCenter.x);
            int targetTop = curRect.top + (screenY - iconCenter.y);
            const BOOL moved = SetWindowPos(host, HWND_TOPMOST, targetLeft, targetTop, winW, winH,
                                            SWP_NOACTIVATE | SWP_SHOWWINDOW);

            // 快速闭环对齐与 Z-order 提升（12ms 步进，通常 15~30ms 即完成，替代原先 320ms+80ms*4 死等！）
            RECT iconRect{};
            NativeTrayButton latestBtn = matchButton;
            bool aligned = false;
            bool insideIcon = false;
            bool hitHost = false;
            wchar_t hitCls[64]{};

            for (int attempt = 0; attempt < 10; ++attempt) {
                Sleep(attempt == 0 ? 12 : 15);
                if (!queryIconScreenRect(iconRect, latestBtn)) break;

                const int cx = (iconRect.left + iconRect.right) / 2;
                const int cy = (iconRect.top + iconRect.bottom) / 2;
                const int rx = screenX - cx;
                const int ry = screenY - cy;
                aligned = (std::abs(rx) <= 2 && std::abs(ry) <= 2);
                insideIcon = aligned && screenX >= iconRect.left - 2 && screenX <= iconRect.right + 2 &&
                             screenY >= iconRect.top - 2 && screenY <= iconRect.bottom + 2;

                if (!aligned) {
                    targetLeft += rx;
                    targetTop += ry;
                    SetWindowPos(host, HWND_TOPMOST, targetLeft, targetTop, winW, winH,
                                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
                    continue;
                }

                hitHost = checkHitHost(hitCls);
                if (insideIcon && hitHost) break;

                // 若被其它 TOPMOST 窗口（如 MacDockTrayPopup / 游戏叠加窗）遮挡，强制抬升到 TOPMOST 最顶层
                SetWindowPos(host, HWND_NOTOPMOST, targetLeft, targetTop, winW, winH,
                             SWP_NOACTIVATE | SWP_SHOWWINDOW);
                SetWindowPos(host, HWND_TOPMOST, targetLeft, targetTop, winW, winH,
                             SWP_NOACTIVATE | SWP_SHOWWINDOW);
                BringWindowToTop(host);
            }

            LOG(L"TrayBridge: native menu moved=%d visible=%d aligned=%d insideIcon=%d hitClass=%s "
                L"icon=%ld,%ld target=%d,%d",
                moved, IsWindowVisible(host) ? 1 : 0, aligned ? 1 : 0, insideIcon ? 1 : 0, hitCls,
                (iconRect.left + iconRect.right) / 2, (iconRect.top + iconRect.bottom) / 2, screenX,
                screenY);

            if (aligned && insideIcon && hitHost) {
                SetCursorPos(screenX, screenY);
                INPUT inputs[2]{};
                inputs[0].type = INPUT_MOUSE;
                inputs[0].mi.dwFlags = MOUSEEVENTF_RIGHTDOWN;
                inputs[1].type = INPUT_MOUSE;
                inputs[1].mi.dwFlags = MOUSEEVENTF_RIGHTUP;
                const UINT sent = SendInput(2, inputs, sizeof(INPUT));
                LOG(L"TrayBridge: native menu SendInput=%u", sent);
                WaitAfterNativeTrayRightClick();
            } else {
                // 即使仍被提权叠加窗遮挡，也回退到向 ToolbarWindow32 直接投递右键消息，绝不直接放弃无反应！
                LOG(L"TrayBridge: native menu occluded (hitClass=%s), fallback to direct toolbar right-click",
                    hitCls);
                SendDirectToolbarRightClick(latestBtn);
                WaitAfterNativeTrayRightClick();
            }

            if (IsWindow(host)) {
                if (openedByUs && IsWindowVisible(host)) {
                    if (IsWindow(toggleButton)) {
                        // 先在可见态点 ^ 按钮，让 Explorer 正常同步关闭状态，避免内部开关标志反转
                        SendMessageW(toggleButton, BM_CLICK, 0, 0);
                        Sleep(10);
                    }
                    if (IsWindowVisible(host)) ShowWindow(host, SW_HIDE);
                }
                SetWindowLongPtrW(host, GWL_EXSTYLE, originalEx);
                if (wasLayered) {
                    SetLayeredWindowAttributes(host, originalKey, originalAlpha, originalFlags);
                }
                SetWindowPos(host, (originalEx & WS_EX_TOPMOST) ? HWND_TOPMOST : HWND_NOTOPMOST,
                             originalRect.left, originalRect.top, 0, 0,
                             SWP_NOSIZE | SWP_NOACTIVATE | (wasVisible ? SWP_SHOWWINDOW : 0));
            }
        }).detach();
    } catch (...) {
        if (IsWindow(host)) {
            if (openedByUs && IsWindowVisible(host) && IsWindow(toggleButton)) {
                SendMessageW(toggleButton, BM_CLICK, 0, 0);
                Sleep(10);
                if (IsWindowVisible(host)) ShowWindow(host, SW_HIDE);
            }
            SetWindowLongPtrW(host, GWL_EXSTYLE, originalEx);
            if (wasLayered) {
                SetLayeredWindowAttributes(host, originalKey, originalAlpha, originalFlags);
            }
            SetWindowPos(host, (originalEx & WS_EX_TOPMOST) ? HWND_TOPMOST : HWND_NOTOPMOST,
                         originalRect.left, originalRect.top, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
        }
        releaseInFlight();
        return false;
    }
    return true;
}
