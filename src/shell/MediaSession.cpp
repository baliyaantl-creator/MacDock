#include "pch.h"

#include "core/StringUtil.h"
#include "shell/AppResolver.h"
#include "shell/Launcher.h"
#include "shell/MediaSession.h"
#include "shell/SystemAudio.h"

namespace {

namespace wmc = winrt::Windows::Media::Control;
namespace wss = winrt::Windows::Storage::Streams;

IconBitmap DecodeBytesWithWic(const uint8_t* data, size_t size) {
    if (!data || size == 0) return {};
    winrt::com_ptr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(wic.put()))) ||
        !wic) {
        return {};
    }
    winrt::com_ptr<IWICStream> stream;
    if (FAILED(wic->CreateStream(stream.put())) || !stream) return {};
    if (FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(data), static_cast<DWORD>(size)))) return {};

    winrt::com_ptr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromStream(stream.get(), nullptr, WICDecodeMetadataCacheOnDemand,
                                            decoder.put())) ||
        !decoder) {
        return {};
    }
    winrt::com_ptr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, frame.put())) || !frame) return {};

    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0) return {};

    winrt::com_ptr<IWICFormatConverter> converter;
    if (FAILED(wic->CreateFormatConverter(converter.put())) || !converter) return {};
    if (FAILED(converter->Initialize(frame.get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                     nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        return {};
    }

    IconBitmap bmp;
    bmp.width = static_cast<int>(w);
    bmp.height = static_cast<int>(h);
    bmp.bgra.resize(static_cast<size_t>(w) * h * 4);
    if (FAILED(converter->CopyPixels(nullptr, w * 4, static_cast<UINT>(bmp.bgra.size()), bmp.bgra.data()))) {
        return {};
    }
    return bmp;
}

IconBitmap ReadThumbnailBitmap(const wss::IRandomAccessStreamReference& thumbRef) {
    if (!thumbRef) return {};
    try {
        const auto stream = thumbRef.OpenReadAsync().get();
        if (!stream) return {};
        const uint64_t sz = stream.Size();
        if (sz == 0 || sz > 8 * 1024 * 1024) return {};
        wss::Buffer buf(static_cast<uint32_t>(sz));
        const auto readBuf = stream.ReadAsync(buf, static_cast<uint32_t>(sz), wss::InputStreamOptions::None).get();
        const uint32_t len = readBuf.Length();
        if (len == 0) return {};
        return DecodeBytesWithWic(readBuf.data(), len);
    } catch (...) {
        return {};
    }
}

std::wstring CleanSourceAppName(const std::wstring& appId) {
    if (appId.empty()) return L"音乐";
    const size_t slash = appId.find_last_of(L"\\/");
    std::wstring name = (slash == std::wstring::npos) ? appId : appId.substr(slash + 1);
    const size_t excl = name.find(L'!');
    if (excl != std::wstring::npos) name = name.substr(0, excl);
    const size_t dot = name.rfind(L".exe");
    if (dot != std::wstring::npos && dot + 4 == name.size()) name = name.substr(0, dot);
    if (_wcsicmp(name.c_str(), L"cloudmusic") == 0) return L"网易云音乐";
    if (_wcsicmp(name.c_str(), L"qqmusic") == 0) return L"QQ音乐";
    if (_wcsicmp(name.c_str(), L"kugou") == 0) return L"酷狗音乐";
    if (_wcsicmp(name.c_str(), L"sodamusic") == 0) return L"汽水音乐";
    if (_wcsicmp(name.c_str(), L"spotify") == 0) return L"Spotify";
    return name.empty() ? L"音乐" : name;
}

std::wstring PrimaryArtistToken(const std::wstring& artist) {
    if (artist.empty()) return {};
    std::wstring out = artist;
    for (const wchar_t* sep : {L" / ", L"/", L"、", L",", L"&", L" feat.", L" ft."}) {
        const size_t pos = out.find(sep);
        if (pos != std::wstring::npos && pos > 0) {
            out = out.substr(0, pos);
            break;
        }
    }
    while (!out.empty() && out.front() == L' ') out.erase(out.begin());
    while (!out.empty() && out.back() == L' ') out.pop_back();
    return out;
}

std::wstring UrlEncodeUtf8(const std::wstring& s) {
    const std::string utf8 = Str::ToUtf8(s);
    std::wstring out;
    out.reserve(utf8.size() * 3);
    constexpr wchar_t kHex[] = L"0123456789ABCDEF";
    for (unsigned char c : utf8) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<wchar_t>(c));
        } else {
            out.push_back(L'%');
            out.push_back(kHex[(c >> 4) & 0xF]);
            out.push_back(kHex[c & 0xF]);
        }
    }
    return out;
}

std::string HttpGetUtf8(const std::wstring& host, const std::wstring& pathAndQuery,
                        const wchar_t* extraHeaders = nullptr) {
    HINTERNET hSession = WinHttpOpen(L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) MacDock/3.1",
                                     WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                     WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return {};
    WinHttpSetTimeouts(hSession, 2200, 2200, 2500, 3000);

    HINTERNET hConn = WinHttpConnect(hSession, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConn) {
        WinHttpCloseHandle(hSession);
        return {};
    }
    HINTERNET hReq = WinHttpOpenRequest(hConn, L"GET", pathAndQuery.c_str(), nullptr, WINHTTP_NO_REFERER,
                                        WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    std::string body;
    const DWORD hdrLen = extraHeaders ? static_cast<DWORD>(-1L) : 0;
    if (hReq &&
        WinHttpSendRequest(hReq, extraHeaders ? extraHeaders : WINHTTP_NO_ADDITIONAL_HEADERS, hdrLen,
                           WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(hReq, nullptr)) {
        DWORD status = 0;
        DWORD statusSz = sizeof(status);
        WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSz, WINHTTP_NO_HEADER_INDEX);
        if (status == 200) {
            DWORD avail = 0;
            while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0 && body.size() < 256 * 1024) {
                const size_t oldSz = body.size();
                body.resize(oldSz + avail);
                DWORD read = 0;
                if (!WinHttpReadData(hReq, body.data() + oldSz, avail, &read)) break;
                body.resize(oldSz + read);
            }
        }
    }
    if (hReq) WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hSession);
    return body;
}

// 引擎 1：网易云音乐官方 Web 歌词接口（国内极速 <150ms，完美覆盖网易云/Remix/Slowed/华语曲库）
std::vector<LyricLine> TryFetchNetEaseLyrics(const std::wstring& title, const std::wstring& artist) {
    using winrt::Windows::Data::Json::JsonObject;
    using winrt::Windows::Data::Json::JsonValueType;

    const std::wstring primArtist = PrimaryArtistToken(artist);
    const std::wstring query = primArtist.empty() ? title : (title + L" " + primArtist);
    const wchar_t* kHeaders = L"Referer: https://music.163.com/\r\n";

    std::string searchRaw = HttpGetUtf8(
        L"music.163.com",
        L"/api/search/get/web?s=" + UrlEncodeUtf8(query) + L"&type=1&offset=0&total=true&limit=5",
        kHeaders);
    if (searchRaw.empty() && !primArtist.empty()) {
        searchRaw = HttpGetUtf8(
            L"music.163.com",
            L"/api/search/get/web?s=" + UrlEncodeUtf8(title) + L"&type=1&offset=0&total=true&limit=5",
            kHeaders);
    }
    if (searchRaw.empty()) return {};

    JsonObject root{nullptr};
    if (!JsonObject::TryParse(Str::FromUtf8(searchRaw), root) || !root.HasKey(L"result")) return {};
    const auto resVal = root.Lookup(L"result");
    if (resVal.ValueType() != JsonValueType::Object) return {};
    const auto resObj = resVal.GetObject();
    if (!resObj.HasKey(L"songs")) return {};
    const auto songsVal = resObj.Lookup(L"songs");
    if (songsVal.ValueType() != JsonValueType::Array) return {};

    const auto songs = songsVal.GetArray();
    const uint32_t maxCheck = std::min<uint32_t>(songs.Size(), 3u);
    for (uint32_t i = 0; i < maxCheck; ++i) {
        if (songs.GetAt(i).ValueType() != JsonValueType::Object) continue;
        const auto sObj = songs.GetAt(i).GetObject();
        if (!sObj.HasKey(L"id")) continue;
        const auto idVal = sObj.Lookup(L"id");
        if (idVal.ValueType() != JsonValueType::Number) continue;
        const int64_t songId = static_cast<int64_t>(idVal.GetNumber());
        if (songId <= 0) continue;

        const std::string lyrRaw = HttpGetUtf8(
            L"music.163.com",
            L"/api/song/lyric?os=pc&id=" + std::to_wstring(songId) + L"&lv=-1&kv=-1&tv=-1",
            kHeaders);
        if (lyrRaw.empty()) continue;

        JsonObject lyrRoot{nullptr};
        if (!JsonObject::TryParse(Str::FromUtf8(lyrRaw), lyrRoot) || !lyrRoot.HasKey(L"lrc")) continue;
        const auto lrcVal = lyrRoot.Lookup(L"lrc");
        if (lrcVal.ValueType() != JsonValueType::Object) continue;
        const auto lrcObj = lrcVal.GetObject();
        if (!lrcObj.HasKey(L"lyric")) continue;
        const auto txtVal = lrcObj.Lookup(L"lyric");
        if (txtVal.ValueType() != JsonValueType::String) continue;

        auto parsed = MediaSession::ParseLrc(std::wstring(txtVal.GetString()));
        if (parsed.size() >= 2) {
            return parsed;
        }
    }
    return {};
}

// 引擎 2：LRCLIB 全球歌词库回退
std::vector<LyricLine> TryFetchLrclibLyrics(const std::wstring& title, const std::wstring& artist) {
    const std::wstring primArtist = PrimaryArtistToken(artist);
    std::wstring path = L"/api/get?track_name=" + UrlEncodeUtf8(title);
    if (!primArtist.empty()) path += L"&artist_name=" + UrlEncodeUtf8(primArtist);
    std::string jsonRaw = HttpGetUtf8(L"lrclib.net", path);
    if (jsonRaw.empty()) {
        std::wstring q = title + (primArtist.empty() ? L"" : (L" " + primArtist));
        jsonRaw = HttpGetUtf8(L"lrclib.net", L"/api/search?q=" + UrlEncodeUtf8(q));
    }
    if (jsonRaw.empty()) return {};

    const std::wstring wide = Str::FromUtf8(jsonRaw);
    winrt::Windows::Data::Json::JsonObject obj{nullptr};
    winrt::Windows::Data::Json::JsonArray arr{nullptr};
    if (winrt::Windows::Data::Json::JsonObject::TryParse(wide, obj) && obj) {
        if (obj.HasKey(L"syncedLyrics")) {
            const auto v = obj.Lookup(L"syncedLyrics");
            if (v.ValueType() == winrt::Windows::Data::Json::JsonValueType::String) {
                return MediaSession::ParseLrc(std::wstring(v.GetString()));
            }
        }
    } else if (winrt::Windows::Data::Json::JsonArray::TryParse(wide, arr) && arr && arr.Size() > 0) {
        for (const auto& elem : arr) {
            if (elem.ValueType() != winrt::Windows::Data::Json::JsonValueType::Object) continue;
            const auto item = elem.GetObject();
            if (item.HasKey(L"syncedLyrics")) {
                const auto v = item.Lookup(L"syncedLyrics");
                if (v.ValueType() == winrt::Windows::Data::Json::JsonValueType::String) {
                    auto parsed = MediaSession::ParseLrc(std::wstring(v.GetString()));
                    if (!parsed.empty()) return parsed;
                }
            }
        }
    }
    return {};
}

// 查找指定进程名的运行中进程 EXE 完整路径与主窗口
bool FindRunningMusicExe(const std::vector<std::wstring>& exeNamesLower, std::wstring& outExePath,
                         HWND& outHwnd) {
    outExePath.clear();
    outHwnd = nullptr;

    std::unordered_map<DWORD, std::wstring> matchedPids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                const std::wstring procLower = AppResolver::NormalizeLower(pe.szExeFile);
                for (const auto& want : exeNamesLower) {
                    if (procLower == want) {
                        std::wstring fullPath;
                        if (HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID)) {
                            wchar_t buf[MAX_PATH * 2]{};
                            DWORD sz = ARRAYSIZE(buf);
                            if (QueryFullProcessImageNameW(hp, 0, buf, &sz)) fullPath = buf;
                            CloseHandle(hp);
                        }
                        if (!fullPath.empty() && outExePath.empty()) outExePath = fullPath;
                        matchedPids.emplace(pe.th32ProcessID, fullPath);
                        break;
                    }
                }
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }

    if (matchedPids.empty()) return false;

    struct FindCtx {
        const std::unordered_map<DWORD, std::wstring>* pids = nullptr;
        HWND bestVisible = nullptr;
        HWND bestHiddenTitled = nullptr;
    } ctx{&matchedPids, nullptr, nullptr};

    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<FindCtx*>(lp);
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (c->pids->find(pid) == c->pids->end()) return TRUE;
            if (GetWindow(hwnd, GW_OWNER) != nullptr) return TRUE;
            const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            if ((ex & WS_EX_TOOLWINDOW) != 0) return TRUE;
            wchar_t title[128]{};
            GetWindowTextW(hwnd, title, ARRAYSIZE(title));
            if (!title[0]) return TRUE;
            if (IsWindowVisible(hwnd)) {
                c->bestVisible = hwnd;
                return FALSE;
            }
            if (!c->bestHiddenTitled) c->bestHiddenTitled = hwnd;
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));

    outHwnd = ctx.bestVisible ? ctx.bestVisible : ctx.bestHiddenTitled;
    return !outExePath.empty() || outHwnd != nullptr;
}

std::wstring FindInstalledMusicAppPath() {
    // 1. 先检查注册表 NotifyIconSettings 历史路径（能精准命中安装在 D:\ / E:\ 自定义盘的网易云/QQ音乐等）
    static const wchar_t* kKnownExes[] = {L"cloudmusic.exe", L"qqmusic.exe", L"sodamusic.exe",
                                          L"kugou.exe",      L"kwmusic.exe", L"spotify.exe",
                                          L"applemusic.exe", L"lx-music-desktop.exe"};
    HKEY hNotify = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\NotifyIconSettings", 0, KEY_READ, &hNotify) ==
        ERROR_SUCCESS) {
        wchar_t subName[128]{};
        for (DWORD idx = 0;; ++idx) {
            DWORD subLen = ARRAYSIZE(subName);
            if (RegEnumKeyExW(hNotify, idx, subName, &subLen, nullptr, nullptr, nullptr, nullptr) !=
                ERROR_SUCCESS) {
                break;
            }
            HKEY sub = nullptr;
            if (RegOpenKeyExW(hNotify, subName, 0, KEY_READ, &sub) == ERROR_SUCCESS) {
                wchar_t exeBuf[MAX_PATH * 2]{};
                DWORD cb = sizeof(exeBuf);
                DWORD type = 0;
                if (RegQueryValueExW(sub, L"ExecutablePath", nullptr, &type,
                                     reinterpret_cast<BYTE*>(exeBuf), &cb) == ERROR_SUCCESS &&
                    exeBuf[0]) {
                    std::wstring p = exeBuf;
                    // 清理设备前缀或环境变量（若有）
                    p = Str::ExpandEnv(p);
                    const std::wstring lower = AppResolver::NormalizeLower(p);
                    for (const wchar_t* kw : kKnownExes) {
                        if (lower.find(kw) != std::wstring::npos &&
                            GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) {
                            RegCloseKey(sub);
                            RegCloseKey(hNotify);
                            return p;
                        }
                    }
                }
                RegCloseKey(sub);
            }
        }
        RegCloseKey(hNotify);
    }

    // 2. 检查常见安装路径与开始菜单快捷方式
    const std::vector<std::wstring> candidates = {
        L"%ProgramFiles(x86)%\\Netease\\CloudMusic\\cloudmusic.exe",
        L"%ProgramFiles%\\Netease\\CloudMusic\\cloudmusic.exe",
        L"%LOCALAPPDATA%\\Netease\\CloudMusic\\cloudmusic.exe",
        L"D:\\CloudMusic\\cloudmusic.exe",
        L"D:\\Program Files (x86)\\Netease\\CloudMusic\\cloudmusic.exe",
        L"%ProgramFiles(x86)%\\Tencent\\QQMusic\\QQMusic.exe",
        L"%APPDATA%\\Spotify\\Spotify.exe",
    };
    for (const auto& c : candidates) {
        const std::wstring exp = Str::ExpandEnv(c);
        if (GetFileAttributesW(exp.c_str()) != INVALID_FILE_ATTRIBUTES) return exp;
    }

    for (REFKNOWNFOLDERID fid : {FOLDERID_CommonPrograms, FOLDERID_Programs}) {
        const std::wstring dir = Str::KnownFolder(fid);
        if (dir.empty()) continue;
        std::error_code ec;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(
                 std::filesystem::path(dir), std::filesystem::directory_options::skip_permission_denied, ec)) {
            if (ec) break;
            if (!entry.is_regular_file(ec)) continue;
            const std::wstring stem = AppResolver::NormalizeLower(entry.path().stem().wstring());
            if (stem.find(L"网易云音乐") != std::wstring::npos || stem.find(L"qq音乐") != std::wstring::npos ||
                stem.find(L"酷狗") != std::wstring::npos || stem.find(L"汽水音乐") != std::wstring::npos ||
                stem.find(L"spotify") != std::wstring::npos) {
                return entry.path().wstring();
            }
        }
    }
    return {};
}

}  // namespace

std::vector<LyricLine> MediaSession::ParseLrc(const std::wstring& lrcText) {
    std::vector<LyricLine> out;
    size_t pos = 0;
    while (pos < lrcText.size()) {
        size_t nl = lrcText.find(L'\n', pos);
        if (nl == std::wstring::npos) nl = lrcText.size();
        std::wstring line = lrcText.substr(pos, nl - pos);
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        pos = nl + 1;

        std::vector<double> stamps;
        size_t p = 0;
        while (p < line.size() && line[p] == L'[') {
            const size_t close = line.find(L']', p);
            if (close == std::wstring::npos) break;
            const std::wstring tag = line.substr(p + 1, close - p - 1);
            const size_t colon = tag.find(L':');
            if (colon != std::wstring::npos && colon > 0) {
                bool allDigits = true;
                for (size_t i = 0; i < colon; ++i) {
                    if (tag[i] < L'0' || tag[i] > L'9') {
                        allDigits = false;
                        break;
                    }
                }
                if (allDigits) {
                    const int mins = _wtoi(tag.substr(0, colon).c_str());
                    const double secs = _wtof(tag.substr(colon + 1).c_str());
                    stamps.push_back(mins * 60.0 + secs);
                }
            }
            p = close + 1;
        }
        if (stamps.empty()) continue;

        std::wstring text = line.substr(p);
        while (!text.empty() && (text.front() == L' ' || text.front() == L'\t')) text.erase(text.begin());
        while (!text.empty() && (text.back() == L' ' || text.back() == L'\t')) text.pop_back();
        if (text.empty()) continue;

        for (double ts : stamps) {
            out.push_back({ts, text});
        }
    }
    std::sort(out.begin(), out.end(),
              [](const LyricLine& a, const LyricLine& b) { return a.timeSec < b.timeSec; });
    return out;
}

void MediaSession::PickLyricAt(const std::vector<LyricLine>& lines, double posSec, std::wstring& outCurrent,
                               std::wstring& outNext) {
    outCurrent.clear();
    outNext.clear();
    if (lines.empty()) return;

    size_t idx = 0;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].timeSec <= posSec + 0.25) {
            idx = i;
        } else {
            break;
        }
    }
    outCurrent = lines[idx].text;
    if (idx + 1 < lines.size()) {
        outNext = lines[idx + 1].text;
    }
}

MediaSession::MediaSession() : m_state(std::make_shared<SharedState>()) {}

MediaSession::~MediaSession() {
    if (m_state) {
        m_state->shuttingDown.store(true);
        {
            std::lock_guard<std::mutex> lock(m_state->wakeMutex);
        }
        m_state->wakeCv.notify_all();
        {
            std::lock_guard<std::mutex> lock(m_state->lyricMutex);
        }
        m_state->lyricCv.notify_all();
    }
    if (m_smtcWorker.joinable()) m_smtcWorker.join();
    if (m_lyricsWorker.joinable()) m_lyricsWorker.join();
}

void MediaSession::EnsureWorkersStarted() {
    std::lock_guard<std::mutex> lock(m_workerStartMutex);
    if (!m_state || m_state->shuttingDown.load()) return;
    if (!m_smtcWorker.joinable()) {
        auto state = m_state;
        m_smtcWorker = std::thread([state]() { SmtcWorkerLoop(state); });
    }
    if (!m_lyricsWorker.joinable()) {
        auto state = m_state;
        m_lyricsWorker = std::thread([state]() { LyricsWorkerLoop(state); });
    }
}

void MediaSession::RequestRefresh(bool force) {
    if (!m_state || m_state->shuttingDown.load()) return;
    EnsureWorkersStarted();
    {
        std::lock_guard<std::mutex> lock(m_state->wakeMutex);
        m_state->needSessionRescan = true;
        m_state->needPlaybackRefresh = true;
        m_state->needPropsRefresh = true;
        m_state->needTimelineRefresh = true;
        if (force) m_state->forceRefresh = true;
    }
    m_state->wakeCv.notify_one();
}

void MediaSession::ResetConnection() {
    if (!m_state || m_state->shuttingDown.load()) return;
    EnsureWorkersStarted();
    {
        std::lock_guard<std::mutex> lock(m_state->wakeMutex);
        m_state->needMgrReset = true;
        m_state->needSessionRescan = true;
        m_state->needPlaybackRefresh = true;
        m_state->needPropsRefresh = true;
        m_state->needTimelineRefresh = true;
        m_state->forceRefresh = true;
    }
    m_state->wakeCv.notify_one();
}

void MediaSession::EnqueueCommand(MediaCommand cmd) {
    if (!m_state || m_state->shuttingDown.load()) return;
    EnsureWorkersStarted();
    {
        std::lock_guard<std::mutex> lock(m_state->wakeMutex);
        if (m_state->pendingCommands.size() < 8) {
            m_state->pendingCommands.push_back(cmd);
        }
    }
    m_state->wakeCv.notify_one();
}

void MediaSession::LyricsWorkerLoop(const std::shared_ptr<SharedState>& state) {
    bool apartmentInit = false;
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        apartmentInit = true;
    } catch (...) {
    }

    while (!state->shuttingDown.load()) {
        std::wstring trackKey, title, artist;
        {
            std::unique_lock<std::mutex> lock(state->lyricMutex);
            state->lyricCv.wait(lock, [&]() {
                return state->shuttingDown.load() || state->hasPendingLyricJob;
            });
            if (state->shuttingDown.load()) break;
            state->hasPendingLyricJob = false;
            trackKey = std::move(state->pendingLyricTrackKey);
            title = std::move(state->pendingLyricTitle);
            artist = std::move(state->pendingLyricArtist);
        }

        if (trackKey.empty() || title.empty()) continue;

        std::vector<LyricLine> parsed;
        try {
            // 1. 优先通过网易云音乐极速检索（原生支持国内网络、网易云与华语/电音混音曲库）
            parsed = TryFetchNetEaseLyrics(title, artist);
            // 2. 若未命中，回退到全球 LRCLIB 歌词库
            if (parsed.empty() && !state->shuttingDown.load()) {
                parsed = TryFetchLrclibLyrics(title, artist);
            }
        } catch (...) {
            parsed.clear();
        }

        if (state->shuttingDown.load()) break;
        std::lock_guard<std::mutex> lock(state->mutex);
        state->fetchedTrackKey = trackKey;
        if (state->lastTrackKey == trackKey) {
            state->lyrics = std::move(parsed);
            state->snapshot.hasSyncedLyrics = !state->lyrics.empty();
            state->snapshot.lyricsLoading = false;
            state->snapshot.lyricsChecked = true;
        }
    }

    if (apartmentInit) {
        try {
            winrt::uninit_apartment();
        } catch (...) {
        }
    }
}

void MediaSession::SmtcWorkerLoop(const std::shared_ptr<SharedState>& state) {
    bool apartmentInit = false;
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        apartmentInit = true;
    } catch (...) {
        return;
    }

    wmc::GlobalSystemMediaTransportControlsSessionManager mgr{nullptr};
    winrt::event_token curSessionTok{};
    winrt::event_token sessionsTok{};
    wmc::GlobalSystemMediaTransportControlsSession cachedSession{nullptr};
    winrt::event_token playbackTok{};
    winrt::event_token propsTok{};
    winrt::event_token timelineTok{};
    DWORD boundExplorerPid = 0;

    auto currentExplorerPid = []() -> DWORD {
        HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
        if (!tray) return 0;
        DWORD pid = 0;
        GetWindowThreadProcessId(tray, &pid);
        return pid;
    };

    auto lastMgrFail = std::chrono::steady_clock::time_point{};
    auto lastSync = std::chrono::steady_clock::time_point{};

    auto revokeSession = [&]() {
        if (cachedSession) {
            try {
                if (playbackTok.value != 0) cachedSession.PlaybackInfoChanged(playbackTok);
            } catch (...) {
            }
            try {
                if (propsTok.value != 0) cachedSession.MediaPropertiesChanged(propsTok);
            } catch (...) {
            }
            try {
                if (timelineTok.value != 0) cachedSession.TimelinePropertiesChanged(timelineTok);
            } catch (...) {
            }
        }
        playbackTok = {};
        propsTok = {};
        timelineTok = {};
        cachedSession = nullptr;
    };

    auto revokeMgr = [&]() {
        revokeSession();
        if (mgr) {
            try {
                if (curSessionTok.value != 0) mgr.CurrentSessionChanged(curSessionTok);
            } catch (...) {
            }
            try {
                if (sessionsTok.value != 0) mgr.SessionsChanged(sessionsTok);
            } catch (...) {
            }
        }
        curSessionTok = {};
        sessionsTok = {};
        mgr = nullptr;
        boundExplorerPid = 0;
    };

    auto ensureMgr = [&]() -> bool {
        // Explorer 重启后（Shell_TrayWnd PID 变化），旧 SMTC Manager 的 NPSM 订阅会静默失效，必须重建！
        const DWORD expPid = currentExplorerPid();
        if (mgr && expPid != 0 && boundExplorerPid != 0 && expPid != boundExplorerPid) {
            revokeMgr();
        }
        if (mgr) return true;
        const auto now = std::chrono::steady_clock::now();
        if (lastMgrFail.time_since_epoch().count() > 0 &&
            std::chrono::duration_cast<std::chrono::seconds>(now - lastMgrFail).count() < 5) {
            return false;
        }
        try {
            mgr = wmc::GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();
            if (!mgr) {
                lastMgrFail = now;
                return false;
            }
            boundExplorerPid = currentExplorerPid();
            std::weak_ptr<SharedState> weakState = state;
            curSessionTok = mgr.CurrentSessionChanged([weakState](const auto&, const auto&) {
                if (auto s = weakState.lock()) {
                    {
                        std::lock_guard<std::mutex> lock(s->wakeMutex);
                        s->needSessionRescan = true;
                        s->needPlaybackRefresh = true;
                        s->needPropsRefresh = true;
                        s->needTimelineRefresh = true;
                    }
                    s->wakeCv.notify_one();
                }
            });
            sessionsTok = mgr.SessionsChanged([weakState](const auto&, const auto&) {
                if (auto s = weakState.lock()) {
                    {
                        std::lock_guard<std::mutex> lock(s->wakeMutex);
                        s->needSessionRescan = true;
                    }
                    s->wakeCv.notify_one();
                }
            });
            return true;
        } catch (...) {
            revokeMgr();
            lastMgrFail = now;
            return false;
        }
    };

    auto bindSession = [&](const wmc::GlobalSystemMediaTransportControlsSession& nextSession,
                           bool& outSessionChanged) {
        outSessionChanged = false;
        if (nextSession == cachedSession) return;
        if (nextSession && cachedSession) {
            try {
                const auto oldPb = cachedSession.GetPlaybackInfo();
                if (oldPb &&
                    oldPb.PlaybackStatus() !=
                        wmc::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Closed &&
                    cachedSession.SourceAppUserModelId() == nextSession.SourceAppUserModelId()) {
                    return;
                }
            } catch (...) {
            }
        }
        outSessionChanged = true;
        revokeSession();
        cachedSession = nextSession;
        if (!cachedSession) return;

        std::weak_ptr<SharedState> weakState = state;
        try {
            playbackTok = cachedSession.PlaybackInfoChanged([weakState](const auto&, const auto&) {
                if (auto s = weakState.lock()) {
                    {
                        std::lock_guard<std::mutex> lock(s->wakeMutex);
                        s->needPlaybackRefresh = true;
                        s->needTimelineRefresh = true;
                    }
                    s->wakeCv.notify_one();
                }
            });
            propsTok = cachedSession.MediaPropertiesChanged([weakState](const auto&, const auto&) {
                if (auto s = weakState.lock()) {
                    {
                        std::lock_guard<std::mutex> lock(s->wakeMutex);
                        s->needPropsRefresh = true;
                        s->needPlaybackRefresh = true;
                    }
                    s->wakeCv.notify_one();
                }
            });
            timelineTok = cachedSession.TimelinePropertiesChanged([weakState](const auto&, const auto&) {
                if (auto s = weakState.lock()) {
                    {
                        std::lock_guard<std::mutex> lock(s->wakeMutex);
                        s->needTimelineRefresh = true;
                    }
                    s->wakeCv.notify_one();
                }
            });
        } catch (...) {
            revokeSession();
        }
    };

    auto pickBestSession = [](const wmc::GlobalSystemMediaTransportControlsSessionManager& m)
        -> wmc::GlobalSystemMediaTransportControlsSession {
        wmc::GlobalSystemMediaTransportControlsSession cur{nullptr};
        try {
            cur = m.GetCurrentSession();
        } catch (...) {
            cur = nullptr;
        }
        auto isPlaying = [](const wmc::GlobalSystemMediaTransportControlsSession& s) -> bool {
            if (!s) return false;
            const auto pb = s.GetPlaybackInfo();
            return pb && pb.PlaybackStatus() ==
                             wmc::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing;
        };
        auto isOpen = [](const wmc::GlobalSystemMediaTransportControlsSession& s) -> bool {
            if (!s) return false;
            const auto pb = s.GetPlaybackInfo();
            return pb && pb.PlaybackStatus() !=
                             wmc::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Closed;
        };

        if (isPlaying(cur)) return cur;

        wmc::GlobalSystemMediaTransportControlsSession firstOpen{nullptr};
        const auto sessions = m.GetSessions();
        if (sessions) {
            const uint32_t count = sessions.Size();
            for (uint32_t i = 0; i < count; ++i) {
                auto s = sessions.GetAt(i);
                if (!s) continue;
                if (isPlaying(s)) return s;
                if (!firstOpen && isOpen(s)) firstOpen = s;
            }
        }
        if (isOpen(cur)) return cur;
        return firstOpen;
    };

    while (!state->shuttingDown.load()) {
        bool doMgrReset = false;
        bool doRescan = false;
        bool doPlayback = false;
        bool doProps = false;
        bool doTimeline = false;
        bool doForce = false;
        std::vector<MediaCommand> cmds;

        {
            std::unique_lock<std::mutex> lock(state->wakeMutex);
            const auto waitDur = std::chrono::seconds(5);
            state->wakeCv.wait_for(lock, waitDur, [&]() {
                return state->shuttingDown.load() || !state->pendingCommands.empty() ||
                       state->needMgrReset || state->needSessionRescan || state->needPlaybackRefresh ||
                       state->needPropsRefresh || state->needTimelineRefresh || state->forceRefresh;
            });
            if (state->shuttingDown.load()) break;

            cmds.swap(state->pendingCommands);
            doMgrReset = state->needMgrReset;
            doRescan = state->needSessionRescan;
            doPlayback = state->needPlaybackRefresh;
            doProps = state->needPropsRefresh;
            doTimeline = state->needTimelineRefresh;
            doForce = state->forceRefresh;

            state->needMgrReset = false;
            state->needSessionRescan = false;
            state->needPlaybackRefresh = false;
            state->needPropsRefresh = false;
            state->needTimelineRefresh = false;
            state->forceRefresh = false;
        }

        if (doMgrReset) {
            revokeMgr();
            lastMgrFail = {};
            doRescan = true;
            doPlayback = true;
            doProps = true;
            doTimeline = true;
        }

        // 事件突发防抖合并：若某些播放器高频连发 SMTC 事件，短暂合并再查询，避免 RPC 放大
        if (cmds.empty() && !doForce && (doRescan || doPlayback || doProps || doTimeline)) {
            const auto sinceLast = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - lastSync);
            if (lastSync.time_since_epoch().count() > 0 && sinceLast.count() < 300) {
                std::unique_lock<std::mutex> lock(state->wakeMutex);
                state->wakeCv.wait_for(
                    lock, std::chrono::milliseconds(300 - sinceLast.count()),
                    [&]() {
                        return state->shuttingDown.load() || !state->pendingCommands.empty() ||
                               state->needMgrReset || state->forceRefresh;
                    });
                if (state->shuttingDown.load()) break;
                if (!state->pendingCommands.empty()) {
                    cmds.insert(cmds.end(), state->pendingCommands.begin(), state->pendingCommands.end());
                    state->pendingCommands.clear();
                }
                if (state->needMgrReset) {
                    revokeMgr();
                    lastMgrFail = {};
                    doRescan = true;
                    doPlayback = true;
                    doProps = true;
                    doTimeline = true;
                    state->needMgrReset = false;
                }
                doRescan = doRescan || state->needSessionRescan;
                doPlayback = doPlayback || state->needPlaybackRefresh;
                doProps = doProps || state->needPropsRefresh;
                doTimeline = doTimeline || state->needTimelineRefresh;
                doForce = doForce || state->forceRefresh;
                state->needSessionRescan = false;
                state->needPlaybackRefresh = false;
                state->needPropsRefresh = false;
                state->needTimelineRefresh = false;
                state->forceRefresh = false;
            }
        }

        // 1. 优先执行媒体控制指令（复用已缓存的 SMTC Session，零额外 RequestAsync）
        for (MediaCommand cmd : cmds) {
            bool handled = false;
            if (ensureMgr()) {
                try {
                    auto target = cachedSession;
                    if (!target) target = pickBestSession(mgr);
                    if (target) {
                        if (cmd == MediaCommand::TogglePlayPause) {
                            handled = target.TryTogglePlayPauseAsync().get();
                        } else if (cmd == MediaCommand::NextTrack) {
                            handled = target.TrySkipNextAsync().get();
                        } else if (cmd == MediaCommand::PrevTrack) {
                            handled = target.TrySkipPreviousAsync().get();
                        }
                    }
                } catch (...) {
                    revokeMgr();
                }
            }
            if (!handled) {
                if (cmd == MediaCommand::TogglePlayPause) SystemAudio::SendMediaPlayPause();
                else if (cmd == MediaCommand::NextTrack) SystemAudio::SendMediaNext();
                else if (cmd == MediaCommand::PrevTrack) SystemAudio::SendMediaPrev();
            }
            doRescan = true;
            doPlayback = true;
            doTimeline = true;
            if (cmd != MediaCommand::TogglePlayPause) doProps = true;
        }

        const auto now = std::chrono::steady_clock::now();
        const bool periodicCheck =
            !doRescan && !doPlayback && !doProps && !doTimeline && !doForce &&
            (lastSync.time_since_epoch().count() == 0 ||
             std::chrono::duration_cast<std::chrono::seconds>(now - lastSync).count() >= 4);
        if (periodicCheck) {
            // 每 5 秒低频兜底：未在播放或无会话时扫描全量会话，正在播放时仅同步状态/时间轴与检查 Explorer PID
            bool currentlyPlaying = false;
            {
                std::lock_guard<std::mutex> lock(state->mutex);
                currentlyPlaying = state->snapshot.hasSession && state->snapshot.playing;
            }
            if (!mgr || !cachedSession || !currentlyPlaying) {
                doRescan = true;
            }
            doPlayback = true;
            doTimeline = true;
        }

        if (!doRescan && !doPlayback && !doProps && !doTimeline && !doForce) continue;
        lastSync = now;

        MediaSnapshot next;
        std::wstring prevTrackKey;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            prevTrackKey = state->lastTrackKey;
            next = state->snapshot;
        }

        std::wstring trackKey = prevTrackKey;
        bool trackChanged = false;
        bool timelineUpdated = false;

        if (ensureMgr()) {
            try {
                if (doRescan || doForce || !cachedSession) {
                    auto session = pickBestSession(mgr);
                    bool sessionChanged = false;
                    bindSession(session, sessionChanged);
                    if (sessionChanged) {
                        doPlayback = true;
                        doProps = true;
                        doTimeline = true;
                    }
                }

                if (cachedSession) {
                    if (doPlayback || doForce || !next.hasSession) {
                        const auto pb = cachedSession.GetPlaybackInfo();
                        const auto status =
                            pb ? pb.PlaybackStatus()
                               : wmc::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Closed;
                        if (status == wmc::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Closed) {
                            // 当前会话已关闭：立即解绑并尝试切换到其它存活会话，避免永久卡在死会话上
                            revokeSession();
                            auto alt = pickBestSession(mgr);
                            if (alt) {
                                bool altChanged = false;
                                bindSession(alt, altChanged);
                                const auto altPb = cachedSession ? cachedSession.GetPlaybackInfo() : nullptr;
                                const auto altStatus =
                                    altPb ? altPb.PlaybackStatus()
                                          : wmc::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Closed;
                                if (altStatus !=
                                    wmc::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Closed) {
                                    next.hasSession = true;
                                    next.playing =
                                        (altStatus ==
                                         wmc::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing);
                                    next.rawAppId = std::wstring(cachedSession.SourceAppUserModelId());
                                    next.sourceApp = CleanSourceAppName(next.rawAppId);
                                    doProps = true;
                                    doTimeline = true;
                                } else {
                                    revokeSession();
                                    next.hasSession = false;
                                    next.playing = false;
                                }
                            } else {
                                next.hasSession = false;
                                next.playing = false;
                            }
                        } else {
                            const bool wasPlaying = next.playing;
                            next.hasSession = true;
                            next.playing =
                                (status ==
                                 wmc::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing);
                            next.rawAppId = std::wstring(cachedSession.SourceAppUserModelId());
                            next.sourceApp = CleanSourceAppName(next.rawAppId);
                            if (!wasPlaying && next.playing) {
                                doProps = true;
                                doTimeline = true;
                            }
                        }
                    }

                    if (next.hasSession && (doTimeline || doForce)) {
                        if (const auto tl = cachedSession.GetTimelineProperties()) {
                            const double pos = std::chrono::duration<double>(tl.Position()).count();
                            const double end = std::chrono::duration<double>(tl.EndTime()).count();
                            next.positionSec = std::max(0.0, pos);
                            next.durationSec = std::max(0.0, end);
                            timelineUpdated = true;
                        }
                    }

                    // 关键：仅在会话切换、收到 MediaPropertiesChanged 事件、标题为空或强制刷新时
                    // 才跨进程调用 TryGetMediaPropertiesAsync()（配合上方 300ms 突发防抖），杜绝高频击打 explorer/NPSM 与播放器！
                    if (next.hasSession && (doProps || doForce || next.title.empty())) {
                        const auto props = cachedSession.TryGetMediaPropertiesAsync().get();
                        if (props) {
                            next.title = std::wstring(props.Title());
                            next.artist = std::wstring(props.Artist());
                            trackKey = next.title + L"|" + next.artist + L"|" + next.sourceApp;
                            if (trackKey != prevTrackKey) {
                                trackChanged = true;
                                next.albumArt = ReadThumbnailBitmap(props.Thumbnail());
                                ++next.artRevision;
                                next.hasSyncedLyrics = false;
                                next.lyricsLoading = !next.title.empty();
                                next.lyricsChecked = false;
                            }
                        }
                    }
                } else {
                    next.hasSession = false;
                    next.playing = false;
                }
            } catch (...) {
                // Explorer 重启或 RPC 断开时清理缓存代理，下轮自动重连
                revokeMgr();
                next.hasSession = false;
                next.playing = false;
            }
        } else {
            next.hasSession = false;
            next.playing = false;
        }

        if (!next.hasSession) {
            next.title.clear();
            next.artist.clear();
            next.sourceApp.clear();
            next.rawAppId.clear();
            next.albumArt = {};
            next.hasSyncedLyrics = false;
            next.lyricsLoading = false;
            next.lyricsChecked = false;
            trackKey.clear();
        }

        if (state->shuttingDown.load()) break;

        bool shouldFetchLyrics = false;
        std::wstring fetchTitle, fetchArtist;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (trackChanged || !next.hasSession) {
                state->lyrics.clear();
                if (!next.hasSession) state->fetchedTrackKey.clear();
            }
            const bool wasPlaying = state->snapshot.playing;
            state->snapshot = std::move(next);
            state->lastTrackKey = trackKey;
            if (timelineUpdated || trackChanged || !state->snapshot.hasSession ||
                wasPlaying != state->snapshot.playing) {
                state->anchorPosSec = state->snapshot.positionSec;
                state->posAnchor = std::chrono::steady_clock::now();
            }

            if (state->snapshot.hasSession && !state->snapshot.title.empty() &&
                state->fetchedTrackKey != trackKey) {
                shouldFetchLyrics = true;
                state->snapshot.lyricsLoading = true;
                fetchTitle = state->snapshot.title;
                fetchArtist = state->snapshot.artist;
            }
        }

        if (shouldFetchLyrics) {
            {
                std::lock_guard<std::mutex> lock(state->lyricMutex);
                state->pendingLyricTrackKey = trackKey;
                state->pendingLyricTitle = std::move(fetchTitle);
                state->pendingLyricArtist = std::move(fetchArtist);
                state->hasPendingLyricJob = true;
            }
            state->lyricCv.notify_one();
        }
    }

    revokeMgr();
    if (apartmentInit) {
        try {
            winrt::uninit_apartment();
        } catch (...) {
        }
    }
}

MediaSnapshot MediaSession::Snapshot() const {
    if (!m_state) return {};
    std::lock_guard<std::mutex> lock(m_state->mutex);
    MediaSnapshot snap = m_state->snapshot;
    if (snap.hasSession) {
        double livePos = m_state->anchorPosSec;
        if (snap.playing && m_state->posAnchor.time_since_epoch().count() > 0) {
            const double elapsed =
                std::chrono::duration<double>(std::chrono::steady_clock::now() - m_state->posAnchor).count();
            livePos += std::clamp(elapsed, 0.0, 30.0);
        }
        if (snap.durationSec > 0.0) livePos = std::min(livePos, snap.durationSec);
        snap.positionSec = livePos;
        if (!m_state->lyrics.empty()) {
            PickLyricAt(m_state->lyrics, livePos, snap.currentLyric, snap.nextLyric);
            snap.hasSyncedLyrics = true;
            snap.lyricsLoading = false;
        }
    }
    return snap;
}

bool MediaSession::ActivateOrLaunchPlayer(const std::wstring& preferredPath) const {
    // 1. 若用户在设置中配置了专属音乐播放器路径，优先激活其运行窗口或直接启动它
    if (!preferredPath.empty()) {
        const std::wstring expanded = Str::ExpandEnv(preferredPath);
        const auto resolved = AppResolver::ResolveConfigTarget(expanded);
        if (!resolved.exeNameLower.empty()) {
            std::wstring runExe;
            HWND runHwnd = nullptr;
            if (FindRunningMusicExe({resolved.exeNameLower}, runExe, runHwnd)) {
                if (runHwnd && IsWindow(runHwnd)) {
                    ShowWindow(runHwnd, IsIconic(runHwnd) ? SW_RESTORE : SW_SHOW);
                    return Launcher::ActivateWindow(runHwnd);
                }
            }
        }
        return Launcher::Launch(expanded);
    }

    // 2. 若当前有正在活动的 SMTC 会话（如 cloudmusic.exe），优先唤起该播放器窗口
    const MediaSnapshot snap = Snapshot();
    if (!snap.rawAppId.empty()) {
        std::wstring stem = AppResolver::NormalizeLower(snap.rawAppId);
        const size_t slash = stem.find_last_of(L"\\/");
        if (slash != std::wstring::npos) stem = stem.substr(slash + 1);
        if (stem.find(L".exe") == std::wstring::npos && stem.find(L'!') == std::wstring::npos) {
            stem += L".exe";
        }
        std::wstring runExe;
        HWND runHwnd = nullptr;
        if (FindRunningMusicExe({stem}, runExe, runHwnd)) {
            if (runHwnd && IsWindow(runHwnd)) {
                ShowWindow(runHwnd, IsIconic(runHwnd) ? SW_RESTORE : SW_SHOW);
                return Launcher::ActivateWindow(runHwnd);
            }
            if (!runExe.empty()) return Launcher::Launch(runExe);
        }
        if (snap.rawAppId.find(L'!') != std::wstring::npos) {
            if (Launcher::Launch(L"shell:AppsFolder\\" + snap.rawAppId)) return true;
        }
    }

    // 3. 自动扫描运行中的主流音乐软件（网易云 / QQ音乐 / 汽水音乐 / 酷狗 / Spotify）
    {
        std::wstring runExe;
        HWND runHwnd = nullptr;
        if (FindRunningMusicExe({L"cloudmusic.exe", L"qqmusic.exe", L"sodamusic.exe", L"kugou.exe",
                                 L"kwmusic.exe", L"spotify.exe", L"lx-music-desktop.exe"},
                                runExe, runHwnd)) {
            if (runHwnd && IsWindow(runHwnd)) {
                ShowWindow(runHwnd, IsIconic(runHwnd) ? SW_RESTORE : SW_SHOW);
                return Launcher::ActivateWindow(runHwnd);
            }
            if (!runExe.empty()) return Launcher::Launch(runExe);
        }
    }

    // 4. 自动启动本机已安装的网易云音乐或其他主流音乐软件
    const std::wstring installed = FindInstalledMusicAppPath();
    if (!installed.empty()) {
        return Launcher::Launch(installed);
    }

    // 5. 兜底启动 Windows 媒体播放器
    return Launcher::Launch(L"mswindowsmusic:");
}

std::wstring MediaSession::DetectInstalledMusicPlayerName(const std::wstring& preferredPath) {
    if (!preferredPath.empty()) {
        return AppResolver::FriendlyNameForPath(Str::ExpandEnv(preferredPath));
    }
    std::wstring runExe;
    HWND runHwnd = nullptr;
    if (FindRunningMusicExe({L"cloudmusic.exe", L"qqmusic.exe", L"sodamusic.exe", L"kugou.exe", L"spotify.exe"},
                            runExe, runHwnd) &&
        !runExe.empty()) {
        return CleanSourceAppName(runExe) + L"（自动识别）";
    }
    const std::wstring installed = FindInstalledMusicAppPath();
    if (!installed.empty()) {
        return CleanSourceAppName(installed) + L"（自动识别）";
    }
    return L"自动识别（网易云 / 系统播放器）";
}

void MediaSession::TogglePlayPause() {
    EnqueueCommand(MediaCommand::TogglePlayPause);
}

void MediaSession::NextTrack() {
    EnqueueCommand(MediaCommand::NextTrack);
}

void MediaSession::PrevTrack() {
    EnqueueCommand(MediaCommand::PrevTrack);
}
