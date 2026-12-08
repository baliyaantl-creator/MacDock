#pragma once

#include <cstdint>
#include <string>

struct BatteryInfo {
    bool hasBattery = false;
    bool charging = false;
    bool acConnected = false;
    int percent = 100;
    int minutesToFull = -1;     // 充电中：预计充满所需分钟数（0 表示已充满，-1 表示未知）
    int minutesRemaining = -1;  // 放电中：预计剩余续航分钟数
    float powerWatts = 0.0f;    // 当前实时充放电功率（W）
    int remainingMwh = 0;
    int maxMwh = 0;
};

struct SystemMetrics {
    float cpuPercent = 0.0f;
    float ramPercent = 0.0f;
    float ramUsedGb = 0.0f;
    float ramTotalGb = 0.0f;
};

class SystemAudio {
public:
    // 系统主音量 [0.0, 1.0] 与静音状态（Core Audio IAudioEndpointVolume）
    static bool GetVolume(float& outLevel, bool& outMuted);
    static bool SetVolume(float level);
    static bool SetMute(bool muted);
    static bool AdjustVolume(float delta);
    static void Shutdown();

    // 物理显示器亮度 [0.0, 1.0]（DDC/CI dxva2，部分笔记本/虚拟屏可能返回 false）
    static bool GetBrightness(HMONITOR monitor, float& outLevel);
    static bool SetBrightness(HMONITOR monitor, float level);

    // 媒体控制快捷键
    static void SendMediaPrev();
    static void SendMediaPlayPause();
    static void SendMediaNext();

    // 网络与电池状态（含剩余电量、充电功率与预计充满时间）
    static bool IsNetworkConnected();
    static BatteryInfo QueryBattery();
    static std::wstring FormatBatteryTimeSummary(const BatteryInfo& bat);

    // 系统深浅色切换（写入 Personalize 注册表并广播 WM_SETTINGCHANGE）
    static bool SetSystemDarkTheme(bool dark);

    // 锁屏、睡眠、注销、重启与关机
    static void LockScreen();
    static void SleepSystem();
    static void SignOutUser();
    static void RestartSystem();
    static void ShutdownSystem();

    // CPU 与内存实时占用采样（按需调用，平时不耗 CPU）
    SystemMetrics SampleMetrics();

private:
    uint64_t m_prevIdle = 0;
    uint64_t m_prevKernel = 0;
    uint64_t m_prevUser = 0;
    bool m_hasPrevCpu = false;
};
