#include "pch.h"

#include <atomic>

#include "core/MathUtil.h"
#include "shell/SystemAudio.h"

namespace {

class AudioDeviceNotifyClient final : public IMMNotificationClient {
public:
    explicit AudioDeviceNotifyClient(std::atomic<bool>* dirtyFlag) : m_dirty(dirtyFlag) {}

    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG n = --m_refs;
        if (n == 0) delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) {
            *ppv = static_cast<IMMNotificationClient*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override {
        if (m_dirty) m_dirty->store(true, std::memory_order_relaxed);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override {
        if (m_dirty) m_dirty->store(true, std::memory_order_relaxed);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override {
        if (flow == eRender && role == eConsole && m_dirty) {
            m_dirty->store(true, std::memory_order_relaxed);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override {
        return S_OK;
    }

private:
    std::atomic<ULONG> m_refs{1};
    std::atomic<bool>* m_dirty = nullptr;
};

struct CachedAudioEndpoint {
    DWORD ownerTid = 0;
    winrt::com_ptr<IMMDeviceEnumerator> enumerator;
    winrt::com_ptr<IAudioEndpointVolume> volume;
    winrt::com_ptr<AudioDeviceNotifyClient> notifyClient;
    std::atomic<bool> dirty{false};
};

CachedAudioEndpoint g_audioCache;

winrt::com_ptr<IAudioEndpointVolume> CreateFreshEndpointVolume() {
    winrt::com_ptr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(enumerator.put()))) ||
        !enumerator) {
        return nullptr;
    }
    winrt::com_ptr<IMMDevice> device;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.put())) || !device) {
        return nullptr;
    }
    winrt::com_ptr<IAudioEndpointVolume> vol;
    if (FAILED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                                reinterpret_cast<void**>(vol.put())))) {
        return nullptr;
    }
    return vol;
}

void InvalidateCachedEndpoint() {
    if (g_audioCache.ownerTid == GetCurrentThreadId()) {
        g_audioCache.volume = nullptr;
    } else {
        g_audioCache.dirty.store(true, std::memory_order_relaxed);
    }
}

winrt::com_ptr<IAudioEndpointVolume> OpenDefaultEndpointVolume() {
    const DWORD tid = GetCurrentThreadId();
    if (g_audioCache.ownerTid == 0) {
        g_audioCache.ownerTid = tid;
    }
    if (g_audioCache.ownerTid != tid) {
        return CreateFreshEndpointVolume();
    }

    if (g_audioCache.dirty.exchange(false, std::memory_order_relaxed)) {
        g_audioCache.volume = nullptr;
    }
    if (g_audioCache.volume) {
        return g_audioCache.volume;
    }

    if (!g_audioCache.enumerator) {
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                    IID_PPV_ARGS(g_audioCache.enumerator.put()))) ||
            !g_audioCache.enumerator) {
            return nullptr;
        }
        g_audioCache.notifyClient.attach(new AudioDeviceNotifyClient(&g_audioCache.dirty));
        if (FAILED(g_audioCache.enumerator->RegisterEndpointNotificationCallback(
                g_audioCache.notifyClient.get()))) {
            g_audioCache.notifyClient = nullptr;
        }
    }

    winrt::com_ptr<IMMDevice> device;
    if (FAILED(g_audioCache.enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.put())) ||
        !device) {
        return nullptr;
    }
    winrt::com_ptr<IAudioEndpointVolume> vol;
    if (FAILED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                                reinterpret_cast<void**>(vol.put()))) ||
        !vol) {
        return nullptr;
    }
    g_audioCache.volume = vol;
    return vol;
}

void SendMediaKey(WORD vk) {
    INPUT inputs[2]{};
    inputs[0].type = INPUT_KEYBOARD;
    inputs[0].ki.wVk = vk;
    inputs[1].type = INPUT_KEYBOARD;
    inputs[1].ki.wVk = vk;
    inputs[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, inputs, sizeof(INPUT));
}

uint64_t FileTimeToU64(const FILETIME& ft) {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | static_cast<uint64_t>(ft.dwLowDateTime);
}

std::wstring FormatMinutesChinese(int mins) {
    if (mins <= 0) return L"不到 1 分钟";
    const int h = mins / 60;
    const int m = mins % 60;
    wchar_t buf[48]{};
    if (h > 0 && m > 0) swprintf_s(buf, L"%d 小时 %d 分钟", h, m);
    else if (h > 0) swprintf_s(buf, L"%d 小时", h);
    else swprintf_s(buf, L"%d 分钟", m);
    return buf;
}

}  // namespace

bool SystemAudio::GetVolume(float& outLevel, bool& outMuted) {
    for (int attempt = 0; attempt < 2; ++attempt) {
        auto vol = OpenDefaultEndpointVolume();
        if (!vol) return false;
        float scalar = 0.0f;
        BOOL muted = FALSE;
        if (SUCCEEDED(vol->GetMasterVolumeLevelScalar(&scalar))) {
            if (FAILED(vol->GetMute(&muted))) muted = FALSE;
            outLevel = mathx::Clamp(scalar, 0.0f, 1.0f);
            outMuted = (muted != FALSE);
            return true;
        }
        InvalidateCachedEndpoint();
    }
    return false;
}

bool SystemAudio::SetVolume(float level) {
    const float clamped = mathx::Clamp(level, 0.0f, 1.0f);
    for (int attempt = 0; attempt < 2; ++attempt) {
        auto vol = OpenDefaultEndpointVolume();
        if (!vol) return false;
        if (clamped > 0.005f) vol->SetMute(FALSE, nullptr);
        if (SUCCEEDED(vol->SetMasterVolumeLevelScalar(clamped, nullptr))) return true;
        InvalidateCachedEndpoint();
    }
    return false;
}

bool SystemAudio::SetMute(bool muted) {
    for (int attempt = 0; attempt < 2; ++attempt) {
        auto vol = OpenDefaultEndpointVolume();
        if (!vol) return false;
        if (SUCCEEDED(vol->SetMute(muted ? TRUE : FALSE, nullptr))) return true;
        InvalidateCachedEndpoint();
    }
    return false;
}

void SystemAudio::Shutdown() {
    if (g_audioCache.ownerTid == GetCurrentThreadId()) {
        if (g_audioCache.enumerator && g_audioCache.notifyClient) {
            g_audioCache.enumerator->UnregisterEndpointNotificationCallback(
                g_audioCache.notifyClient.get());
        }
        g_audioCache.volume = nullptr;
        g_audioCache.notifyClient = nullptr;
        g_audioCache.enumerator = nullptr;
        g_audioCache.ownerTid = 0;
    }
}

bool SystemAudio::AdjustVolume(float delta) {
    float cur = 0.5f;
    bool muted = false;
    if (!GetVolume(cur, muted)) return false;
    return SetVolume(cur + delta);
}

bool SystemAudio::GetBrightness(HMONITOR monitor, float& outLevel) {
    if (!monitor) monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    DWORD count = 0;
    if (!GetNumberOfPhysicalMonitorsFromHMONITOR(monitor, &count) || count == 0) return false;
    std::vector<PHYSICAL_MONITOR> mons(count);
    if (!GetPhysicalMonitorsFromHMONITOR(monitor, count, mons.data())) return false;

    DWORD lo = 0, cur = 0, hi = 100;
    const bool ok = GetMonitorBrightness(mons[0].hPhysicalMonitor, &lo, &cur, &hi) != FALSE && hi > lo;
    DestroyPhysicalMonitors(count, mons.data());
    if (!ok) return false;
    outLevel = mathx::Clamp(static_cast<float>(cur - lo) / static_cast<float>(hi - lo), 0.0f, 1.0f);
    return true;
}

bool SystemAudio::SetBrightness(HMONITOR monitor, float level) {
    if (!monitor) monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    DWORD count = 0;
    if (!GetNumberOfPhysicalMonitorsFromHMONITOR(monitor, &count) || count == 0) return false;
    std::vector<PHYSICAL_MONITOR> mons(count);
    if (!GetPhysicalMonitorsFromHMONITOR(monitor, count, mons.data())) return false;

    DWORD lo = 0, cur = 0, hi = 100;
    bool ok = false;
    if (GetMonitorBrightness(mons[0].hPhysicalMonitor, &lo, &cur, &hi) && hi > lo) {
        const DWORD val = lo + static_cast<DWORD>(std::lround(mathx::Clamp(level, 0.0f, 1.0f) * (hi - lo)));
        ok = SetMonitorBrightness(mons[0].hPhysicalMonitor, val) != FALSE;
    }
    DestroyPhysicalMonitors(count, mons.data());
    return ok;
}

void SystemAudio::SendMediaPrev() { SendMediaKey(VK_MEDIA_PREV_TRACK); }
void SystemAudio::SendMediaPlayPause() { SendMediaKey(VK_MEDIA_PLAY_PAUSE); }
void SystemAudio::SendMediaNext() { SendMediaKey(VK_MEDIA_NEXT_TRACK); }

bool SystemAudio::IsNetworkConnected() {
    DWORD flags = 0;
    return InternetGetConnectedState(&flags, 0) != FALSE;
}

BatteryInfo SystemAudio::QueryBattery() {
    BatteryInfo info;
    SYSTEM_POWER_STATUS sps{};
    if (!GetSystemPowerStatus(&sps)) return info;
    if (sps.BatteryFlag == 128 || sps.BatteryFlag == 255 || sps.BatteryLifePercent == 255) {
        info.hasBattery = false;
        return info;
    }
    info.hasBattery = true;
    info.percent = std::clamp<int>(sps.BatteryLifePercent, 0, 100);
    info.acConnected = (sps.ACLineStatus == 1);
    info.charging = info.acConnected || ((sps.BatteryFlag & 8) != 0);
    if (!info.acConnected && sps.BatteryLifeTime != static_cast<DWORD>(-1)) {
        info.minutesRemaining = static_cast<int>(sps.BatteryLifeTime / 60);
    }

    SYSTEM_BATTERY_STATE sbs{};
    if (CallNtPowerInformation(SystemBatteryState, nullptr, 0, &sbs, sizeof(sbs)) == 0 &&
        sbs.BatteryPresent) {
        info.maxMwh = static_cast<int>(sbs.MaxCapacity);
        info.remainingMwh = static_cast<int>(sbs.RemainingCapacity);
        const int32_t rateMw = static_cast<int32_t>(sbs.Rate);
        if (rateMw != 0 && std::abs(rateMw) < 250000) {
            info.powerWatts = std::fabs(static_cast<float>(rateMw) / 1000.0f);
        }

        if (info.acConnected || sbs.Charging) {
            info.charging = true;
            if (info.percent >= 100 || (info.maxMwh > 0 && info.remainingMwh >= info.maxMwh)) {
                info.minutesToFull = 0;
            } else if (rateMw > 150 && info.maxMwh > info.remainingMwh) {
                const int64_t diffMwh = static_cast<int64_t>(info.maxMwh - info.remainingMwh);
                info.minutesToFull = std::clamp(static_cast<int>((diffMwh * 60) / rateMw), 1, 900);
            } else {
                // 部分笔记本固件瞬态不报告充电速率时，按标准恒流-恒压曲线估算预计充满时间
                info.minutesToFull = std::max(2, static_cast<int>(std::lround((100 - info.percent) * 1.15f)));
            }
        } else if (sbs.Discharging || !info.acConnected) {
            const int absRate = std::abs(rateMw);
            if (info.minutesRemaining < 0 && absRate > 150 && info.remainingMwh > 0) {
                info.minutesRemaining =
                    std::clamp(static_cast<int>((static_cast<int64_t>(info.remainingMwh) * 60) / absRate), 1, 1440);
            }
            if (info.minutesRemaining < 0) {
                info.minutesRemaining = std::max(5, info.percent * 3);
            }
        }
    } else if (info.charging) {
        info.minutesToFull = (info.percent >= 100) ? 0 : std::max(2, (100 - info.percent));
    }

    return info;
}

std::wstring SystemAudio::FormatBatteryTimeSummary(const BatteryInfo& bat) {
    if (!bat.hasBattery) return L"交流电源供电（台式机）";
    if (bat.acConnected || bat.charging) {
        if (bat.percent >= 100 || bat.minutesToFull == 0) {
            return L"电池已充满 · 正在使用电源适配器";
        }
        if (bat.minutesToFull > 0) {
            return L"预计充满还需 " + FormatMinutesChinese(bat.minutesToFull);
        }
        return L"正在充电中";
    }
    if (bat.minutesRemaining > 0) {
        return L"预计剩余续航 " + FormatMinutesChinese(bat.minutesRemaining);
    }
    return L"正在使用电池供电";
}

bool SystemAudio::SetSystemDarkTheme(bool dark) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER,
                        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 0, nullptr, 0,
                        KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    const DWORD lightVal = dark ? 0u : 1u;
    RegSetValueExW(key, L"AppsUseLightTheme", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&lightVal),
                   sizeof(lightVal));
    RegSetValueExW(key, L"SystemUsesLightTheme", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&lightVal),
                   sizeof(lightVal));
    RegCloseKey(key);

    DWORD_PTR res = 0;
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
                        reinterpret_cast<LPARAM>(L"ImmersiveColorSet"), SMTO_ABORTIFHUNG, 150, &res);
    return true;
}

void SystemAudio::LockScreen() {
    LockWorkStation();
}

void SystemAudio::SleepSystem() {
    SetSuspendState(FALSE, FALSE, FALSE);
}

void SystemAudio::SignOutUser() {
    ExitWindowsEx(EWX_LOGOFF, 0);
}

void SystemAudio::RestartSystem() {
    ShellExecuteW(nullptr, L"open", L"shutdown.exe", L"/r /t 0", nullptr, SW_HIDE);
}

void SystemAudio::ShutdownSystem() {
    ShellExecuteW(nullptr, L"open", L"shutdown.exe", L"/s /t 0", nullptr, SW_HIDE);
}

SystemMetrics SystemAudio::SampleMetrics() {
    SystemMetrics m;

    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof(mem);
    if (GlobalMemoryStatusEx(&mem) && mem.ullTotalPhys > 0) {
        m.ramPercent = static_cast<float>(mem.dwMemoryLoad);
        constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
        m.ramTotalGb = static_cast<float>(mem.ullTotalPhys / kGiB);
        m.ramUsedGb = static_cast<float>((mem.ullTotalPhys - mem.ullAvailPhys) / kGiB);
    }

    FILETIME idle{}, kernel{}, user{};
    if (GetSystemTimes(&idle, &kernel, &user)) {
        const uint64_t i = FileTimeToU64(idle);
        const uint64_t k = FileTimeToU64(kernel);
        const uint64_t u = FileTimeToU64(user);
        if (m_hasPrevCpu) {
            const uint64_t dIdle = i - m_prevIdle;
            const uint64_t dTotal = (k - m_prevKernel) + (u - m_prevUser);
            if (dTotal > 0) {
                const double busy = static_cast<double>(dTotal - std::min(dIdle, dTotal)) /
                                    static_cast<double>(dTotal);
                m.cpuPercent = mathx::Clamp(static_cast<float>(busy * 100.0), 0.0f, 100.0f);
            }
        }
        m_prevIdle = i;
        m_prevKernel = k;
        m_prevUser = u;
        m_hasPrevCpu = true;
    }

    return m;
}
