#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "shell/IconExtractor.h"

struct LyricLine {
    double timeSec = 0.0;
    std::wstring text;
};

struct MediaSnapshot {
    bool hasSession = false;
    bool playing = false;
    std::wstring title;
    std::wstring artist;
    std::wstring sourceApp;
    std::wstring rawAppId;
    IconBitmap albumArt;
    uint32_t artRevision = 0;

    double positionSec = 0.0;
    double durationSec = 0.0;
    std::wstring currentLyric;
    std::wstring nextLyric;
    bool hasSyncedLyrics = false;
    bool lyricsLoading = false;
    bool lyricsChecked = false;
};

// 异步封装 Windows SMTC + 网易云音乐/全球双引擎实时 LRC 同步歌词检索 + 关联音乐软件唤起。
class MediaSession {
public:
    MediaSession();
    ~MediaSession();

    void RequestRefresh(bool force = false);
    void ResetConnection();
    MediaSnapshot Snapshot() const;

    void TogglePlayPause();
    void NextTrack();
    void PrevTrack();

    // 唤起或启动用户配置的音乐软件（若未配置则自动识别当前播放源或本机网易云/QQ音乐/酷狗/Spotify）。
    bool ActivateOrLaunchPlayer(const std::wstring& preferredPath) const;
    static std::wstring DetectInstalledMusicPlayerName(const std::wstring& preferredPath);

    // 纯函数解析 LRC 格式歌词（便于单元测试）。
    static std::vector<LyricLine> ParseLrc(const std::wstring& lrcText);
    static void PickLyricAt(const std::vector<LyricLine>& lines, double posSec, std::wstring& outCurrent,
                            std::wstring& outNext);

private:
    enum class MediaCommand {
        TogglePlayPause,
        NextTrack,
        PrevTrack,
    };

    struct SharedState {
        mutable std::mutex mutex;
        MediaSnapshot snapshot;
        std::wstring lastTrackKey;
        std::wstring fetchedTrackKey;
        std::vector<LyricLine> lyrics;
        std::chrono::steady_clock::time_point posAnchor{};
        double anchorPosSec = 0.0;

        // 常驻 MTA 工作线程同步状态（避免轮询反复 detach 线程与 init/uninit MTA 引发 COM/NPSM 风暴）
        std::mutex wakeMutex;
        std::condition_variable wakeCv;
        bool needMgrReset = false;
        bool needSessionRescan = true;
        bool needPlaybackRefresh = true;
        bool needPropsRefresh = true;
        bool needTimelineRefresh = true;
        bool forceRefresh = false;
        std::vector<MediaCommand> pendingCommands;
        std::atomic<bool> shuttingDown{false};

        // 独立歌词 HTTP 抓取线程同步状态（不阻塞 SMTC 事件响应）
        std::mutex lyricMutex;
        std::condition_variable lyricCv;
        bool hasPendingLyricJob = false;
        std::wstring pendingLyricTrackKey;
        std::wstring pendingLyricTitle;
        std::wstring pendingLyricArtist;
    };

    void EnsureWorkersStarted();
    void EnqueueCommand(MediaCommand cmd);
    static void SmtcWorkerLoop(const std::shared_ptr<SharedState>& state);
    static void LyricsWorkerLoop(const std::shared_ptr<SharedState>& state);

    std::shared_ptr<SharedState> m_state;
    std::mutex m_workerStartMutex;
    std::thread m_smtcWorker;
    std::thread m_lyricsWorker;
};
