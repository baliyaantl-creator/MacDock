#include "pch.h"

#include "core/StringUtil.h"
#include "shell/AppResolver.h"

namespace {

#pragma pack(push, 1)
struct ReparseAppExecLink {
    DWORD ReparseTag;
    WORD ReparseDataLength;
    WORD Reserved;
    DWORD Version;
    WCHAR Strings[1];
};
#pragma pack(pop)

std::wstring FileNameLower(const std::wstring& lowerPath) {
    const size_t pos = lowerPath.find_last_of(L"\\/");
    return pos == std::wstring::npos ? lowerPath : lowerPath.substr(pos + 1);
}

}  // namespace

std::wstring AppResolver::NormalizeLower(const std::wstring& s) {
    std::wstring out = Str::ExpandEnv(s);
    if (!out.empty()) CharLowerBuffW(out.data(), static_cast<DWORD>(out.size()));
    return out;
}

std::wstring AppResolver::ResolveShortcutTarget(const std::wstring& lnkPath) {
    if (lnkPath.size() < 4 || _wcsicmp(lnkPath.c_str() + lnkPath.size() - 4, L".lnk") != 0) {
        return {};
    }
    winrt::com_ptr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(link.put()))) ||
        !link) {
        return {};
    }
    auto persist = link.try_as<IPersistFile>();
    if (!persist || FAILED(persist->Load(lnkPath.c_str(), STGM_READ))) return {};

    wchar_t resolved[MAX_PATH]{};
    if (SUCCEEDED(link->GetPath(resolved, MAX_PATH, nullptr, SLGP_RAWPATH)) && resolved[0] != L'\0') {
        return Str::ExpandEnv(resolved);
    }
    return {};
}

bool AppResolver::ResolveAppExecAlias(const std::wstring& path, std::wstring& outAumid,
                                      std::wstring& outRealExe) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0) return false;

    HANDLE h = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    BYTE buf[4096]{};
    DWORD bytes = 0;
    const BOOL ok = DeviceIoControl(h, FSCTL_GET_REPARSE_POINT, nullptr, 0, buf, sizeof(buf), &bytes, nullptr);
    CloseHandle(h);
    if (!ok || bytes < sizeof(ReparseAppExecLink)) return false;

    const auto* rp = reinterpret_cast<const ReparseAppExecLink*>(buf);
    if (rp->ReparseTag != 0x8000001BL) return false;

    const wchar_t* p = rp->Strings;
    const wchar_t* end = reinterpret_cast<const wchar_t*>(buf + bytes);
    std::vector<std::wstring> parts;
    while (p < end && *p && parts.size() < 4) {
        parts.emplace_back(p);
        p += wcslen(p) + 1;
    }
    if (parts.size() >= 2) outAumid = parts[1];
    if (parts.size() >= 3) outRealExe = parts[2];
    return !outAumid.empty() || !outRealExe.empty();
}

std::wstring AppResolver::FriendlyNameForPath(const std::wstring& path) {
    const std::wstring expanded = Str::ExpandEnv(path);
    if (expanded.empty()) return {};

    std::wstring cacheKey = expanded;
    CharLowerBuffW(cacheKey.data(), static_cast<DWORD>(cacheKey.size()));

    static std::mutex s_nameCacheMutex;
    static std::unordered_map<std::wstring, std::wstring> s_nameCache;
    {
        std::lock_guard<std::mutex> lock(s_nameCacheMutex);
        if (auto it = s_nameCache.find(cacheKey); it != s_nameCache.end()) {
            return it->second;
        }
    }

    std::wstring resolved;
    SHFILEINFOW sfi{};
    if (SHGetFileInfoW(expanded.c_str(), 0, &sfi, sizeof(sfi), SHGFI_DISPLAYNAME) &&
        sfi.szDisplayName[0] != L'\0') {
        resolved = sfi.szDisplayName;
        if (resolved.size() > 4 && _wcsicmp(resolved.c_str() + resolved.size() - 4, L".exe") == 0) {
            resolved.resize(resolved.size() - 4);
        } else if (resolved.size() > 4 && _wcsicmp(resolved.c_str() + resolved.size() - 4, L".lnk") == 0) {
            resolved.resize(resolved.size() - 4);
        }
    } else {
        const std::filesystem::path p(expanded);
        resolved = p.stem().wstring();
    }

    if (!resolved.empty()) {
        std::lock_guard<std::mutex> lock(s_nameCacheMutex);
        if (s_nameCache.size() > 512) s_nameCache.clear();
        s_nameCache.emplace(std::move(cacheKey), resolved);
    }
    return resolved;
}

ResolvedAppIdentity AppResolver::ResolveConfigTarget(const std::wstring& target,
                                                     const std::wstring& fallbackName) {
    ResolvedAppIdentity id;
    const std::wstring expanded = Str::ExpandEnv(target);
    id.targetPath = expanded;
    id.displayName = fallbackName.empty() ? FriendlyNameForPath(expanded) : fallbackName;

    if (_wcsnicmp(expanded.c_str(), L"ms-settings:", 12) == 0) {
        id.aumidLower = L"windows.immersivecontrolpanel_cw5n1h2txyewy!microsoft.windows.immersivecontrolpanel";
        return id;
    }
    if (_wcsnicmp(expanded.c_str(), L"shell:AppsFolder\\", 17) == 0) {
        id.aumidLower = NormalizeLower(expanded.substr(17));
        return id;
    }

    std::wstring effectivePath = expanded;
    if (std::wstring lnkTarget = ResolveShortcutTarget(expanded); !lnkTarget.empty()) {
        effectivePath = lnkTarget;
        id.targetPath = effectivePath;
    }

    std::wstring aumid, realExe;
    if (ResolveAppExecAlias(effectivePath, aumid, realExe)) {
        if (!aumid.empty()) id.aumidLower = NormalizeLower(aumid);
        if (!realExe.empty()) {
            id.targetPath = realExe;
            id.exePathLower = NormalizeLower(realExe);
            id.exeNameLower = FileNameLower(id.exePathLower);
        }
        return id;
    }

    const std::wstring lower = NormalizeLower(effectivePath);
    if (lower.size() >= 4 && lower.compare(lower.size() - 4, 4, L".exe") == 0) {
        id.exePathLower = lower;
        id.exeNameLower = FileNameLower(lower);
    }
    return id;
}

bool AppResolver::Matches(const ResolvedAppIdentity& pinned, const std::wstring& winExeLower,
                          const std::wstring& winAumidLower) {
    if (!pinned.aumidLower.empty() && !winAumidLower.empty()) {
        if (pinned.aumidLower == winAumidLower) return true;
        // 比较 PackageFamilyName（感叹号之前部分），兼容同包多入口
        const size_t pBang = pinned.aumidLower.find(L'!');
        const size_t wBang = winAumidLower.find(L'!');
        if (pBang != std::wstring::npos && wBang != std::wstring::npos &&
            pinned.aumidLower.compare(0, pBang, winAumidLower, 0, wBang) == 0) {
            return true;
        }
    }
    // 某些 MSIX/商店应用进程无法通过 GetApplicationUserModelId 取到 AUMID，
    // 但可执行文件位于 ...\WindowsApps\<PackageFamilyName>_...\ 下。
    // 用该包族名与固定项的 AUMID 前缀比较，避免运行后左侧/右侧重复出现。
    if (!pinned.aumidLower.empty() && !winExeLower.empty()) {
        static const std::wstring kWinAppsMarker = L"\\windowsapps\\";
        static const std::wstring kSysAppsMarker = L"\\systemapps\\";
        size_t marker = winExeLower.find(kWinAppsMarker);
        if (marker == std::wstring::npos) marker = winExeLower.find(kSysAppsMarker);
        if (marker != std::wstring::npos) {
            const bool sysApps = winExeLower.compare(marker, kSysAppsMarker.size(), kSysAppsMarker) == 0;
            const size_t start = marker + (sysApps ? kSysAppsMarker.size() : kWinAppsMarker.size());
            const size_t slash = winExeLower.find(L'\\', start);
            const std::wstring folder = winExeLower.substr(start, slash - start);
            // 目录名形如 PackageName_1.2.3.0_x64__PublisherId；
            // PackageFamilyName = PackageName_PublisherId（第一段 + 最后一段）。
            const size_t firstUnder = folder.find(L'_');
            const size_t lastUnder = folder.rfind(L'_');
            if (firstUnder != std::wstring::npos && lastUnder != std::wstring::npos &&
                lastUnder > firstUnder) {
                const std::wstring family =
                    folder.substr(0, firstUnder) + L"_" + folder.substr(lastUnder + 1);
                if (pinned.aumidLower.rfind(family + L"!", 0) == 0) return true;
            }
        }
    }
    if (!pinned.exePathLower.empty() && !winExeLower.empty()) {
        if (pinned.exePathLower == winExeLower) return true;
        // 同名系统/浏览器主进程兼容（如 notepad.exe 被 WindowsApps 重定向到 Store Notepad）
        if (!pinned.exeNameLower.empty() && pinned.exeNameLower == FileNameLower(winExeLower)) {
            return true;
        }
    }
    return false;
}
