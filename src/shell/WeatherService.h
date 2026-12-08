#pragma once

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>

struct WeatherSnapshot {
    bool loaded = false;
    bool loading = false;
    std::wstring city = L"本地天气";
    std::wstring condition = L"多云";
    std::wstring tempC = L"--";
    std::wstring feelsLikeC = L"--";
    std::wstring highLow = L"-- / --";
    std::wstring humidity = L"--%";
    int iconKind = 1;  // 0=晴, 1=多云, 2=雨, 3=雪, 4=雷阵雨
};

// 异步轻量天气服务（通过 WinHTTP 拉取 wttr.in 实时天气 JSON，30 分钟缓存，零阻塞）。
class WeatherService {
public:
    WeatherService();
    ~WeatherService();

    void RequestRefresh(const std::wstring& city, bool force = false);
    WeatherSnapshot Snapshot() const;

private:
    struct SharedState {
        mutable std::mutex mutex;
        WeatherSnapshot snap;
        std::wstring lastCity;
        std::chrono::steady_clock::time_point lastFetch{};
        std::chrono::steady_clock::time_point lastAttempt{};
        std::atomic<bool> fetching{false};
        std::atomic<bool> shuttingDown{false};
    };

    static void FetchWorker(const std::shared_ptr<SharedState>& state, std::wstring city);

    std::shared_ptr<SharedState> m_state;
};
