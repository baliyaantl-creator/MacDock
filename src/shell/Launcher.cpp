#include "pch.h"

#include <exdisp.h>
#include <shldisp.h>

#include "core/Log.h"
#include "core/StringUtil.h"
#include "shell/AppResolver.h"
#include "shell/Launcher.h"

namespace {

std::mutex g_launchDebounceMutex;
std::unordered_map<std::wstring, ULONGLONG> g_recentLaunchMs;

bool IsShortcutFile(const std::wstring& path) {
    if (path.size() < 4) return false;
    const std::wstring ext = AppResolver::NormalizeLower(path.substr(path.size() - 4));
    return ext == L".lnk" || ext == L".url";
}

bool TryShellExecute(const std::wstring& file, const std::wstring& args, const std::wstring& workDir,
                     const wchar_t* verb) {
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = verb;
    sei.lpFile = file.c_str();
    sei.lpParameters = args.empty() ? nullptr : args.c_str();
    sei.lpDirectory = workDir.empty() ? nullptr : workDir.c_str();
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) != FALSE;
}

// 委托给当前桌面 explorer.exe 启动（IShellDispatch2::ShellExecute）：
// 1. 子进程父进程为 explorer.exe，自动继承桌面最新实时环境变量与正常用户会话上下文；
// 2. 避免继承 MacDock 开机早期固化的环境变量块、工作目录或 manifest 上下文导致应用掉登录；
// 3. 对 .lnk 传空 workDir，完整保留快捷方式自身的 WorkingDirectory 与启动参数。
bool TryShellExecuteViaExplorer(const std::wstring& file, const std::wstring& args,
                                const std::wstring& workDir) {
    winrt::com_ptr<IShellWindows> shellWindows;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER,
                                IID_PPV_ARGS(shellWindows.put()))) ||
        !shellWindows) {
        return false;
    }

    VARIANT vEmpty{};
    VariantInit(&vEmpty);
    long hwndDesk = 0;
    winrt::com_ptr<IDispatch> deskDisp;
    if (FAILED(shellWindows->FindWindowSW(&vEmpty, &vEmpty, SWC_DESKTOP, &hwndDesk,
                                          SWFO_NEEDDISPATCH, deskDisp.put())) ||
        !deskDisp) {
        return false;
    }

    winrt::com_ptr<IServiceProvider> sp;
    if (FAILED(deskDisp->QueryInterface(IID_PPV_ARGS(sp.put()))) || !sp) return false;

    winrt::com_ptr<IShellBrowser> browser;
    if (FAILED(sp->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(browser.put()))) || !browser) {
        return false;
    }

    winrt::com_ptr<IShellView> view;
    if (FAILED(browser->QueryActiveShellView(view.put())) || !view) return false;

    winrt::com_ptr<IDispatch> bgDisp;
    if (FAILED(view->GetItemObject(SVGIO_BACKGROUND, IID_PPV_ARGS(bgDisp.put()))) || !bgDisp) {
        return false;
    }

    winrt::com_ptr<IShellFolderViewDual> folderView;
    if (FAILED(bgDisp->QueryInterface(IID_PPV_ARGS(folderView.put()))) || !folderView) return false;

    winrt::com_ptr<IDispatch> appDisp;
    if (FAILED(folderView->get_Application(appDisp.put())) || !appDisp) return false;

    winrt::com_ptr<IShellDispatch2> shellDisp;
    if (FAILED(appDisp->QueryInterface(IID_PPV_ARGS(shellDisp.put()))) || !shellDisp) return false;

    BSTR bFile = SysAllocString(file.c_str());
    if (!bFile) return false;

    VARIANT vArgs{};
    VariantInit(&vArgs);
    if (!args.empty()) {
        vArgs.vt = VT_BSTR;
        vArgs.bstrVal = SysAllocString(args.c_str());
    }

    VARIANT vDir{};
    VariantInit(&vDir);
    if (!workDir.empty()) {
        vDir.vt = VT_BSTR;
        vDir.bstrVal = SysAllocString(workDir.c_str());
    }

    VARIANT vOp{};
    VariantInit(&vOp);

    VARIANT vShow{};
    VariantInit(&vShow);
    vShow.vt = VT_I4;
    vShow.lVal = SW_SHOWNORMAL;

    const HRESULT hr = shellDisp->ShellExecute(bFile, vArgs, vDir, vOp, vShow);

    SysFreeString(bFile);
    VariantClear(&vArgs);
    VariantClear(&vDir);
    VariantClear(&vOp);
    VariantClear(&vShow);
    return SUCCEEDED(hr);
}

bool TryActivateUwpAumid(const std::wstring& aumid) {
    if (aumid.empty()) return false;
    winrt::com_ptr<IApplicationActivationManager> aam;
    if (FAILED(CoCreateInstance(CLSID_ApplicationActivationManager, nullptr, CLSCTX_LOCAL_SERVER,
                                IID_PPV_ARGS(aam.put()))) ||
        !aam) {
        return false;
    }
    DWORD pid = 0;
    return SUCCEEDED(aam->ActivateApplication(aumid.c_str(), nullptr, AO_NONE, &pid));
}

void SplitCommandLine(const std::wstring& cmd, std::wstring& outExe, std::wstring& outArgs) {
    outExe.clear();
    outArgs.clear();
    std::wstring s = cmd;
    while (!s.empty() && s.front() == L' ') s.erase(s.begin());
    if (s.empty()) return;

    if (s.front() == L'"') {
        const size_t close = s.find(L'"', 1);
        if (close != std::wstring::npos) {
            outExe = s.substr(1, close - 1);
            if (close + 1 < s.size()) outArgs = s.substr(close + 1);
        } else {
            outExe = s.substr(1);
        }
    } else {
        const size_t exePos = AppResolver::NormalizeLower(s).find(L".exe");
        if (exePos != std::wstring::npos) {
            outExe = s.substr(0, exePos + 4);
            if (exePos + 4 < s.size()) outArgs = s.substr(exePos + 4);
        } else {
            const size_t sp = s.find(L' ');
            if (sp == std::wstring::npos) outExe = s;
            else {
                outExe = s.substr(0, sp);
                outArgs = s.substr(sp + 1);
            }
        }
    }
    while (!outArgs.empty() && outArgs.front() == L' ') outArgs.erase(outArgs.begin());
}

std::wstring SearchUninstallRegistry(const std::wstring& appName, const std::wstring& resolvedExePath) {
    const std::wstring wantName = AppResolver::NormalizeLower(appName);
    const std::wstring exeLower = AppResolver::NormalizeLower(resolvedExePath);
    const std::wstring exeDirLower =
        exeLower.empty() ? L"" : AppResolver::NormalizeLower(Str::ParentDirectory(resolvedExePath));
    const std::wstring exeStemLower =
        exeLower.empty() ? L"" : AppResolver::NormalizeLower(std::filesystem::path(resolvedExePath).stem().wstring());

    struct RegHive {
        HKEY root;
        const wchar_t* path;
    };
    static const RegHive kHives[] = {
        {HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall"},
        {HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall"},
        {HKEY_LOCAL_MACHINE, L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall"},
    };

    std::wstring fuzzyMatchCmd;

    for (const auto& hv : kHives) {
        HKEY hRoot = nullptr;
        if (RegOpenKeyExW(hv.root, hv.path, 0, KEY_READ, &hRoot) != ERROR_SUCCESS) continue;

        wchar_t subName[256]{};
        for (DWORD idx = 0;; ++idx) {
            DWORD subLen = ARRAYSIZE(subName);
            if (RegEnumKeyExW(hRoot, idx, subName, &subLen, nullptr, nullptr, nullptr, nullptr) !=
                ERROR_SUCCESS) {
                break;
            }
            HKEY sub = nullptr;
            if (RegOpenKeyExW(hRoot, subName, 0, KEY_READ, &sub) != ERROR_SUCCESS) continue;

            auto readStr = [&](const wchar_t* valName) -> std::wstring {
                wchar_t buf[1024]{};
                DWORD cb = sizeof(buf);
                if (RegQueryValueExW(sub, valName, nullptr, nullptr, reinterpret_cast<BYTE*>(buf), &cb) ==
                    ERROR_SUCCESS) {
                    return buf;
                }
                return {};
            };

            const std::wstring dispName = readStr(L"DisplayName");
            const std::wstring uninst = readStr(L"UninstallString");
            const std::wstring instLoc = readStr(L"InstallLocation");
            const std::wstring dispIcon = readStr(L"DisplayIcon");
            RegCloseKey(sub);

            if (uninst.empty()) continue;

            const std::wstring dispLower = AppResolver::NormalizeLower(dispName);
            const std::wstring locLower = AppResolver::NormalizeLower(instLoc);
            const std::wstring iconLower = AppResolver::NormalizeLower(dispIcon);

            // 精确匹配可执行文件目录或图标路径
            if (!exeDirLower.empty() && exeDirLower.size() > 6) {
                if ((!locLower.empty() && exeDirLower.find(locLower) != std::wstring::npos) ||
                    (!iconLower.empty() && !exeLower.empty() && iconLower.find(exeLower) != std::wstring::npos)) {
                    RegCloseKey(hRoot);
                    return uninst;
                }
            }
            if (!wantName.empty() && dispLower == wantName) {
                RegCloseKey(hRoot);
                return uninst;
            }
            if (fuzzyMatchCmd.empty()) {
                if ((!wantName.empty() && wantName.size() >= 2 &&
                     (dispLower.find(wantName) != std::wstring::npos ||
                      wantName.find(dispLower) != std::wstring::npos) &&
                     !dispLower.empty()) ||
                    (!exeStemLower.empty() && exeStemLower.size() >= 3 &&
                     dispLower.find(exeStemLower) != std::wstring::npos)) {
                    fuzzyMatchCmd = uninst;
                }
            }
        }
        RegCloseKey(hRoot);
    }
    return fuzzyMatchCmd;
}

// 恢复最小化窗口时保持其最大化状态。
// SW_RESTORE 会把“先最大化、再最小化”的窗口还原成普通大小，
// 这里读取 WINDOWPLACEMENT 的 WPF_RESTORETOMAXIMIZED 标志，需要时用 SW_SHOWMAXIMIZED。
void RestoreWindowPreservingState(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd) || !IsIconic(hwnd)) return;
    WINDOWPLACEMENT wp{};
    wp.length = sizeof(wp);
    const bool placementOk = GetWindowPlacement(hwnd, &wp) != FALSE;
    const bool placementMax = placementOk && (wp.flags & WPF_RESTORETOMAXIMIZED) != 0;
    // 部分应用（Chromium/Electron 等）最小化后不会设置 WPF_RESTORETOMAXIMIZED，
    // 但会保留 WS_MAXIMIZE 样式位，作为兜底判断。
    const bool styleMax = (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_MAXIMIZE) != 0;
    const bool wasMaximized = placementMax || styleMax;
    LOG(L"Launcher: restore hwnd=%p placementMax=%d styleMax=%d flags=0x%X showCmd=%d action=%s",
        hwnd, placementMax ? 1 : 0, styleMax ? 1 : 0, wp.flags, wp.showCmd,
        wasMaximized ? L"MAXIMIZE" : L"RESTORE");

    // 使用单次异步 ShowWindowAsync 恢复窗口，避免同时堆叠 SC_RESTORE + 同步 SetWindowPlacement +
    // 多次 ShowWindowAsync 造成跨进程窗口状态竞争或 UI 线程短暂卡死；120ms 后再按需补一次最大化。
    ShowWindowAsync(hwnd, wasMaximized ? SW_SHOWMAXIMIZED : SW_RESTORE);

    // 个别应用会在恢复后立刻把自己的状态改回普通大小；延迟检查并补一次最大化。
    try {
        std::thread([hwnd, wasMaximized]() {
            Sleep(120);
            if (!IsWindow(hwnd)) return;
            const bool iconic = IsIconic(hwnd) != FALSE;
            const bool zoomed = IsZoomed(hwnd) != FALSE;
            LOG(L"Launcher: restore followup hwnd=%p iconic=%d zoomed=%d forced=%d", hwnd,
                iconic ? 1 : 0, zoomed ? 1 : 0, wasMaximized ? 1 : 0);
            if (wasMaximized && !iconic && !zoomed) {
                ShowWindowAsync(hwnd, SW_MAXIMIZE);
            }
        }).detach();
    } catch (...) {
    }
}

}  // namespace

bool Launcher::Launch(const std::wstring& target, const std::wstring& args) {
    if (target.empty()) return false;
    const std::wstring expanded = Str::ExpandEnv(target);
    // 绝不覆盖 .lnk / .url 快捷方式自身配置的工作目录（否则会把 Antigravity.lnk 等工作目录强改成 Desktop！）
    const bool shortcut = IsShortcutFile(expanded);
    const std::wstring workDir = shortcut ? L"" : Str::ParentDirectory(expanded);

    // UWP / 商店应用必须优先走 IApplicationActivationManager：
    // ShellExecuteEx 对 shell:AppsFolder\ 经常“返回成功但应用并未启动”，
    // 且激活过程中可能长时间阻塞（点击 Dock 图标表现为没反应/卡死）。
    if (_wcsnicmp(expanded.c_str(), L"shell:AppsFolder\\", 17) == 0) {
        if (TryActivateUwpAumid(expanded.substr(17))) {
            LOG(L"Launcher: launched UWP %s", expanded.c_str());
            return true;
        }
    }

    // 普通本地文件/快捷方式优先委托给桌面 explorer.exe 启动，完全对齐桌面双击的会话与环境变量上下文
    const bool isShellUri = (_wcsnicmp(expanded.c_str(), L"shell:", 6) == 0) ||
                            (expanded.find(L"://") != std::wstring::npos);
    const bool pathExists = !isShellUri && (GetFileAttributesW(expanded.c_str()) != INVALID_FILE_ATTRIBUTES);
    if ((pathExists || isShellUri) && TryShellExecuteViaExplorer(expanded, args, workDir)) {
        LOG(L"Launcher: launched via Explorer target=%s shortcut=%d", expanded.c_str(), shortcut ? 1 : 0);
        return true;
    }

    if (TryShellExecute(expanded, args, workDir, nullptr)) {
        LOG(L"Launcher: launched via ShellExecuteEx target=%s", expanded.c_str());
        return true;
    }
    if (TryShellExecute(expanded, args, workDir, L"open")) {
        LOG(L"Launcher: launched via ShellExecuteEx(open) target=%s", expanded.c_str());
        return true;
    }
    if (_wcsnicmp(expanded.c_str(), L"shell:AppsFolder\\", 17) == 0) {
        if (TryActivateUwpAumid(expanded.substr(17))) {
            return true;
        }
    }
    if (args.empty() && TryShellExecute(L"explorer.exe", L"\"" + expanded + L"\"", L"", nullptr)) {
        return true;
    }

    LOG(L"Launcher: failed to launch (%lu) %s", GetLastError(), expanded.c_str());
    return false;
}

void Launcher::LaunchAsync(const std::wstring& target, const std::wstring& args) {
    if (target.empty()) return;

    // 1.5s 同目标启动防连点：开机或磁盘繁忙时避免手抖连点同时拉起两个 Electron 主进程竞争配置/登录锁
    {
        const std::wstring key = AppResolver::NormalizeLower(target) + L"|" + args;
        const ULONGLONG now = GetTickCount64();
        std::lock_guard<std::mutex> lock(g_launchDebounceMutex);
        auto it = g_recentLaunchMs.find(key);
        if (it != g_recentLaunchMs.end() && now - it->second < 1500) {
            LOG(L"Launcher: debounced duplicate launch target=%s", target.c_str());
            return;
        }
        g_recentLaunchMs[key] = now;
        if (g_recentLaunchMs.size() > 64) {
            for (auto p = g_recentLaunchMs.begin(); p != g_recentLaunchMs.end();) {
                if (now - p->second > 10000) p = g_recentLaunchMs.erase(p);
                else ++p;
            }
        }
    }

    try {
        std::thread([target, args]() {
            // UWP 激活与 IShellWindows 桌面委托启动需要本线程初始化 STA COM。
            const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            Launch(target, args);
            if (SUCCEEDED(hr)) CoUninitialize();
        }).detach();
    } catch (...) {
        // 极端情况下线程创建失败：退回同步启动，至少保证功能可用。
        Launch(target, args);
    }
}

bool Launcher::ActivateWindow(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return false;

    RestoreWindowPreservingState(hwnd);
    if (GetForegroundWindow() == hwnd) return true;

    if (SetForegroundWindow(hwnd) != FALSE && GetForegroundWindow() == hwnd) {
        return true;
    }

    // 使用 SwitchToThisWindow（与 Alt+Tab 相同的系统路径）绕过前台锁。
    // 切勿使用 AttachThreadInput：目标进程消息循环无响应时，附加输入队列会把
    // Dock 自己的输入队列一起挂死，表现为点击 Dock 后整个桌面卡死。
    using SwitchToThisWindowFn = void(WINAPI*)(HWND, BOOL);
    static SwitchToThisWindowFn switchToThisWindow = reinterpret_cast<SwitchToThisWindowFn>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "SwitchToThisWindow"));
    if (switchToThisWindow) {
        switchToThisWindow(hwnd, TRUE);
    }
    if (GetForegroundWindow() != hwnd) {
        BringWindowToTop(hwnd);
    }
    return GetForegroundWindow() == hwnd;
}

bool Launcher::MinimizeWindow(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return false;
    return ShowWindowAsync(hwnd, SW_MINIMIZE) != FALSE;
}

HWND Launcher::ActivateOrToggleApp(const std::vector<HWND>& hwnds) {
    std::vector<HWND> valid;
    for (HWND h : hwnds) {
        if (h && IsWindow(h)) valid.push_back(h);
    }
    if (valid.empty()) return nullptr;

    const HWND fg = GetForegroundWindow();
    size_t fgIndex = valid.size();
    for (size_t i = 0; i < valid.size(); ++i) {
        if (valid[i] == fg) {
            fgIndex = i;
            break;
        }
    }

    if (fgIndex < valid.size()) {
        if (valid.size() == 1) {
            // 唯一窗口即使仍是前台，只要已经最小化，点击 Dock 必须恢复而不是再次最小化。
            if (IsIconic(valid[0])) {
                ActivateWindow(valid[0]);
                return nullptr;
            }
            ShowWindowAsync(valid[0], SW_MINIMIZE);
            return valid[0];
        }
        ActivateWindow(valid[(fgIndex + 1) % valid.size()]);
        return nullptr;
    }

    for (HWND h : valid) {
        if (!IsIconic(h)) {
            ActivateWindow(h);
            return nullptr;
        }
    }

    // 所有窗口都最小化时，优先恢复“最大化后最小化”的那个窗口，
    // 避免多窗口应用先恢复了一个普通大小的小窗口，看起来像是丢失最大化状态。
    HWND maximizedCandidate = nullptr;
    for (HWND h : valid) {
        WINDOWPLACEMENT wp{};
        wp.length = sizeof(wp);
        const bool maxed =
            (GetWindowPlacement(h, &wp) != FALSE && (wp.flags & WPF_RESTORETOMAXIMIZED) != 0) ||
            (GetWindowLongPtrW(h, GWL_STYLE) & WS_MAXIMIZE) != 0;
        if (maxed) {
            maximizedCandidate = h;
            break;
        }
    }
    HWND chosen = maximizedCandidate ? maximizedCandidate : valid[0];
    LOG(L"Launcher: activate app windows=%zu chosen=%p maximizedCandidate=%d", valid.size(), chosen,
        maximizedCandidate ? 1 : 0);
    ActivateWindow(chosen);
    return nullptr;
}

void Launcher::TileWindow(HWND hwnd, int mode) {
    if (!hwnd || !IsWindow(hwnd)) return;
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);

    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return;

    const RECT wa = mi.rcWork;
    const int waW = wa.right - wa.left;
    const int waH = wa.bottom - wa.top;

    if (mode == 3) {
        ShowWindow(hwnd, SW_MAXIMIZE);
        ActivateWindow(hwnd);
        return;
    }

    if (IsZoomed(hwnd)) ShowWindow(hwnd, SW_RESTORE);

    RECT rc{};
    if (mode == 0) {
        GetWindowRect(hwnd, &rc);
        int w = std::min(static_cast<int>(rc.right - rc.left), static_cast<int>(waW * 0.82));
        int h = std::min(static_cast<int>(rc.bottom - rc.top), static_cast<int>(waH * 0.82));
        w = std::max(w, 420);
        h = std::max(h, 300);
        const int x = wa.left + (waW - w) / 2;
        const int y = wa.top + (waH - h) / 2;
        SetWindowPos(hwnd, nullptr, x, y, w, h, SWP_NOZORDER | SWP_SHOWWINDOW);
    } else if (mode == 1) {
        SetWindowPos(hwnd, nullptr, wa.left, wa.top, waW / 2, waH, SWP_NOZORDER | SWP_SHOWWINDOW);
    } else if (mode == 2) {
        SetWindowPos(hwnd, nullptr, wa.left + waW / 2, wa.top, waW - waW / 2, waH, SWP_NOZORDER | SWP_SHOWWINDOW);
    }
    ActivateWindow(hwnd);
}

void Launcher::SendWinKeyCombo(WORD vk) {
    INPUT inputs[4]{};
    inputs[0].type = INPUT_KEYBOARD;
    inputs[0].ki.wVk = VK_LWIN;
    inputs[1].type = INPUT_KEYBOARD;
    inputs[1].ki.wVk = vk;
    inputs[2].type = INPUT_KEYBOARD;
    inputs[2].ki.wVk = vk;
    inputs[2].ki.dwFlags = KEYEVENTF_KEYUP;
    inputs[3].type = INPUT_KEYBOARD;
    inputs[3].ki.wVk = VK_LWIN;
    inputs[3].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(4, inputs, sizeof(INPUT));
}

void Launcher::OpenQuickSettings() { SendWinKeyCombo('A'); }

void Launcher::OpenWifiFlyout() {
    if (!Launch(L"ms-availablenetworks:")) Launch(L"ms-settings:network-wifi");
}

void Launcher::OpenBluetoothSettings() { Launch(L"ms-settings:bluetooth"); }

void Launcher::FocusSystemTray() { SendWinKeyCombo('B'); }

std::wstring Launcher::ResolveShortcutTarget(const std::wstring& target) {
    std::wstring expanded = Str::ExpandEnv(target);
    if (expanded.size() > 4 &&
        _wcsicmp(expanded.c_str() + expanded.size() - 4, L".lnk") == 0 &&
        GetFileAttributesW(expanded.c_str()) != INVALID_FILE_ATTRIBUTES) {
        winrt::com_ptr<IShellLinkW> sl;
        if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(sl.put()))) &&
            sl) {
            winrt::com_ptr<IPersistFile> pf;
            if (SUCCEEDED(sl->QueryInterface(IID_PPV_ARGS(pf.put()))) && pf &&
                SUCCEEDED(pf->Load(expanded.c_str(), STGM_READ))) {
                wchar_t realBuf[MAX_PATH * 2]{};
                if (SUCCEEDED(sl->GetPath(realBuf, ARRAYSIZE(realBuf), nullptr, SLGP_RAWPATH)) &&
                    realBuf[0]) {
                    const std::wstring realExp = Str::ExpandEnv(realBuf);
                    if (GetFileAttributesW(realExp.c_str()) != INVALID_FILE_ATTRIBUTES) {
                        return realExp;
                    }
                }
            }
        }
    }
    return expanded;
}

bool Launcher::OpenFileLocation(const std::wstring& target) {
    // 1. 若是 shell:AppsFolder\<ExeOrPath>（Win32 注册在 AppsFolder 中的传统应用），尝试解析其可执行文件
    std::wstring candidate = Str::ExpandEnv(target);
    if (_wcsnicmp(candidate.c_str(), L"shell:AppsFolder\\", 17) == 0) {
        const std::wstring aumid = candidate.substr(17);
        // 部分 Win32 应用在 AppsFolder 的 AUMID 直接就是完整路径或带已知目录 GUID
        if (aumid.size() > 3 && aumid[1] == L':' &&
            GetFileAttributesW(aumid.c_str()) != INVALID_FILE_ATTRIBUTES) {
            candidate = aumid;
        } else if (!aumid.empty() && aumid.front() == L'{') {
            const size_t close = aumid.find(L'}');
            if (close != std::wstring::npos) {
                GUID kfid{};
                if (SUCCEEDED(CLSIDFromString(aumid.substr(0, close + 1).c_str(), &kfid))) {
                    const std::wstring base = Str::KnownFolder(kfid);
                    if (!base.empty()) {
                        const std::wstring joined = base + aumid.substr(close + 1);
                        if (GetFileAttributesW(joined.c_str()) != INVALID_FILE_ATTRIBUTES) {
                            candidate = joined;
                        }
                    }
                }
            }
        }
    }

    std::wstring path = ResolveShortcutTarget(candidate);
    if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        const auto resolved = AppResolver::ResolveConfigTarget(target);
        path = ResolveShortcutTarget(resolved.targetPath);
    }

    if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        // 若是 UWP 商店应用，打开系统应用目录供查看
        if (_wcsnicmp(candidate.c_str(), L"shell:AppsFolder\\", 17) == 0) {
            return Launch(L"explorer.exe", L"shell:AppsFolder");
        }
        return false;
    }

    PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(path.c_str());
    if (pidl) {
        const HRESULT hr = SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
        ILFree(pidl);
        if (SUCCEEDED(hr)) return true;
    }
    return Launch(L"explorer.exe", L"/select,\"" + path + L"\"");
}

bool Launcher::UninstallApp(const std::wstring& appName, const std::wstring& target, HWND ownerHwnd) {
    const std::wstring resolvedPath = ResolveShortcutTarget(target);
    const std::wstring uninstCmd = SearchUninstallRegistry(appName, resolvedPath);

    if (!uninstCmd.empty()) {
        const std::wstring prompt =
            L"确定要打开「" + appName + L"」的卸载向导吗？\n\n卸载命令：\n" + uninstCmd;
        if (MessageBoxW(ownerHwnd, prompt.c_str(), L"卸载应用", MB_YESNO | MB_ICONQUESTION) != IDYES) {
            return false;
        }
        std::wstring exe, args;
        SplitCommandLine(uninstCmd, exe, args);
        if (!exe.empty() && Launch(exe, args)) {
            return true;
        }
    }

    // UWP / Microsoft Store 应用或绿色版软件：打开系统「已安装的应用」页直接管理卸载
    const std::wstring msg =
        L"正在为您打开 Windows「已安装的应用」设置页，可在列表中搜索「" + appName + L"」完成卸载。";
    MessageBoxW(ownerHwnd, msg.c_str(), L"卸载应用", MB_OK | MB_ICONINFORMATION);
    if (!Launch(L"ms-settings:appsfeatures")) {
        return Launch(L"appwiz.cpl");
    }
    return true;
}

void Launcher::CloseWindowsGracefully(const std::vector<HWND>& hwnds) {
    for (HWND h : hwnds) {
        if (h && IsWindow(h)) {
            PostMessageW(h, WM_CLOSE, 0, 0);
        }
    }
}

void Launcher::ForceQuitProcesses(const std::vector<DWORD>& pids) {
    for (DWORD pid : pids) {
        if (pid == 0 || pid == GetCurrentProcessId()) continue;
        if (HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pid)) {
            TerminateProcess(h, 1);
            CloseHandle(h);
        }
    }
}

void Launcher::EmptyRecycleBin(HWND ownerHwnd) {
    SHEmptyRecycleBinW(ownerHwnd, nullptr, 0);
}

bool Launcher::MoveFilesToRecycleBin(const std::vector<std::wstring>& paths, HWND ownerHwnd) {
    if (paths.empty()) return false;

    winrt::com_ptr<IFileOperation> fileOp;
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(fileOp.put()))) ||
        !fileOp) {
        return false;
    }

    fileOp->SetOwnerWindow(ownerHwnd);
    fileOp->SetOperationFlags(FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOF_NOCONFIRMATION);

    bool anyAdded = false;
    for (const auto& p : paths) {
        winrt::com_ptr<IShellItem> item;
        if (SUCCEEDED(SHCreateItemFromParsingName(p.c_str(), nullptr, IID_PPV_ARGS(item.put()))) && item) {
            if (SUCCEEDED(fileOp->DeleteItem(item.get(), nullptr))) {
                anyAdded = true;
            }
        }
    }
    if (!anyAdded) return false;
    return SUCCEEDED(fileOp->PerformOperations());
}
