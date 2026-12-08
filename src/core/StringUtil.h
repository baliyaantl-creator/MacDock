#pragma once

#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace Str {

inline std::wstring FromUtf8(std::string_view s) {
    if (s.empty()) return {};
    const int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

inline std::string ToUtf8(std::wstring_view s) {
    if (s.empty()) return {};
    const int len = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len, nullptr, nullptr);
    return out;
}

inline std::wstring ExpandEnv(const std::wstring& s) {
    if (s.find(L'%') == std::wstring::npos) return s;
    const DWORD len = ExpandEnvironmentStringsW(s.c_str(), nullptr, 0);
    if (len == 0) return s;
    std::wstring out(len, L'\0');
    ExpandEnvironmentStringsW(s.c_str(), out.data(), len);
    if (!out.empty() && out.back() == L'\0') out.pop_back();
    return out;
}

inline std::wstring KnownFolder(REFKNOWNFOLDERID id) {
    struct CachedFolder {
        KNOWNFOLDERID id;
        std::wstring path;
    };
    static std::mutex s_mu;
    static std::vector<CachedFolder> s_cache;
    {
        std::lock_guard<std::mutex> lock(s_mu);
        for (const auto& entry : s_cache) {
            if (IsEqualGUID(entry.id, id)) return entry.path;
        }
    }

    PWSTR raw = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &raw)) && raw) out = raw;
    CoTaskMemFree(raw);

    if (!out.empty()) {
        std::lock_guard<std::mutex> lock(s_mu);
        for (const auto& entry : s_cache) {
            if (IsEqualGUID(entry.id, id)) return entry.path;
        }
        s_cache.push_back({id, out});
    }
    return out;
}

inline std::wstring EnvVar(const wchar_t* name) {
    const DWORD len = GetEnvironmentVariableW(name, nullptr, 0);
    if (len == 0) return {};
    std::wstring out(len, L'\0');
    GetEnvironmentVariableW(name, out.data(), len);
    if (!out.empty() && out.back() == L'\0') out.pop_back();
    return out;
}

inline std::wstring RoamingDataDir() {
    if (auto overrideDir = EnvVar(L"MACDOCK_DATA_DIR"); !overrideDir.empty()) return overrideDir;
    return KnownFolder(FOLDERID_RoamingAppData) + L"\\MacDock";
}

inline std::wstring LocalDataDir() {
    if (auto overrideDir = EnvVar(L"MACDOCK_DATA_DIR"); !overrideDir.empty()) return overrideDir;
    return KnownFolder(FOLDERID_LocalAppData) + L"\\MacDock";
}

// "C:\dir\app.exe" -> "C:\dir"；非文件系统路径（如 shell:AppsFolder\...）返回空。
inline std::wstring ParentDirectory(const std::wstring& path) {
    const bool isFsPath = (path.size() > 2 && path[1] == L':') || path.rfind(L"\\\\", 0) == 0;
    if (!isFsPath) return {};
    const size_t pos = path.find_last_of(L"\\/");
    return pos == std::wstring::npos ? std::wstring{} : path.substr(0, pos);
}

}  // namespace Str
