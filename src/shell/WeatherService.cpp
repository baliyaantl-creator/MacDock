#include "pch.h"

#include "core/StringUtil.h"
#include "shell/WeatherService.h"

namespace {

using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValueType;

std::wstring UrlEncode(const std::wstring& s) {
    const std::string u = Str::ToUtf8(s);
    std::wstring out;
    constexpr wchar_t kHex[] = L"0123456789ABCDEF";
    for (unsigned char c : u) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' ||
            c == '_') {
            out.push_back(static_cast<wchar_t>(c));
        } else {
            out.push_back(L'%');
            out.push_back(kHex[(c >> 4) & 0xF]);
            out.push_back(kHex[c & 0xF]);
        }
    }
    return out;
}

std::wstring ReadJsonStr(const JsonObject& o, std::wstring_view k, const std::wstring& def = L"") {
    if (!o || !o.HasKey(k)) return def;
    const auto v = o.Lookup(k);
    return (v.ValueType() == JsonValueType::String) ? std::wstring(v.GetString()) : def;
}

std::wstring FirstArrayObjValue(const JsonObject& o, std::wstring_view arrKey, std::wstring_view valKey) {
    if (!o || !o.HasKey(arrKey)) return {};
    const auto v = o.Lookup(arrKey);
    if (v.ValueType() != JsonValueType::Array) return {};
    const auto arr = v.GetArray();
    if (arr.Size() == 0 || arr.GetAt(0).ValueType() != JsonValueType::Object) return {};
    return ReadJsonStr(arr.GetAt(0).GetObject(), valKey);
}

int ClassifyWeatherCode(int code) {
    if (code == 113) return 0;  // 晴
    if (code == 200 || code == 386 || code == 389 || code == 392 || code == 395) return 4;  // 雷阵雨
    if (code == 179 || code == 227 || code == 230 || (code >= 320 && code <= 338) || code == 368 ||
        code == 371) {
        return 3;  // 雪
    }
    if (code >= 176) return 2;  // 雨/雾雨
    return 1;                   // 多云/阴
}

std::string FetchWttrJson(const std::wstring& city) {
    HINTERNET hSession = WinHttpOpen(L"MacDock/3.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return {};
    WinHttpSetTimeouts(hSession, 3000, 3000, 3000, 4000);
    HINTERNET hConn = WinHttpConnect(hSession, L"wttr.in", INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConn) {
        WinHttpCloseHandle(hSession);
        return {};
    }
    const std::wstring path = L"/" + (city.empty() ? L"" : UrlEncode(city)) + L"?format=j1&lang=zh-cn";
    HINTERNET hReq = WinHttpOpenRequest(hConn, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                        WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    std::string body;
    if (hReq && WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(hReq, nullptr)) {
        DWORD status = 0, sz = sizeof(status);
        WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
        if (status == 200) {
            DWORD avail = 0;
            while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0 && body.size() < 256 * 1024) {
                const size_t old = body.size();
                body.resize(old + avail);
                DWORD read = 0;
                if (!WinHttpReadData(hReq, body.data() + old, avail, &read)) break;
                body.resize(old + read);
            }
        }
    }
    if (hReq) WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hSession);
    return body;
}

}  // namespace

WeatherService::WeatherService() : m_state(std::make_shared<SharedState>()) {}

WeatherService::~WeatherService() {
    if (m_state) m_state->shuttingDown.store(true);
}

void WeatherService::RequestRefresh(const std::wstring& city, bool force) {
    if (!m_state) return;
    {
        std::lock_guard<std::mutex> lock(m_state->mutex);
        const auto now = std::chrono::steady_clock::now();
        const bool sameCity = (city == m_state->lastCity);
        const bool freshEnough =
            m_state->snap.loaded &&
            std::chrono::duration_cast<std::chrono::minutes>(now - m_state->lastFetch).count() < 25;
        // 离线或 wttr.in 超时失败后退避 3 分钟再重试，避免每 2.4 秒无限起线程与建 HTTPS 连接
        const bool failedRecently =
            !m_state->snap.loaded && m_state->lastAttempt.time_since_epoch().count() > 0 &&
            std::chrono::duration_cast<std::chrono::seconds>(now - m_state->lastAttempt).count() < 180;
        if (!force && sameCity && (freshEnough || failedRecently)) return;
        m_state->lastCity = city;
        m_state->lastAttempt = now;
        m_state->snap.loading = true;
    }

    bool exp = false;
    if (!m_state->fetching.compare_exchange_strong(exp, true)) return;

    auto state = m_state;
    std::thread([state, city]() {
        try {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            FetchWorker(state, city);
            winrt::uninit_apartment();
        } catch (...) {
        }
        state->fetching.store(false);
    }).detach();
}

void WeatherService::FetchWorker(const std::shared_ptr<SharedState>& state, std::wstring city) {
    const std::string raw = FetchWttrJson(city);
    WeatherSnapshot parsed;
    parsed.loading = false;

    if (!raw.empty()) {
        JsonObject root{nullptr};
        if (JsonObject::TryParse(Str::FromUtf8(raw), root) && root) {
            if (root.HasKey(L"current_condition") &&
                root.Lookup(L"current_condition").ValueType() == JsonValueType::Array) {
                const auto ccArr = root.Lookup(L"current_condition").GetArray();
                if (ccArr.Size() > 0 && ccArr.GetAt(0).ValueType() == JsonValueType::Object) {
                    const auto cc = ccArr.GetAt(0).GetObject();
                    parsed.tempC = ReadJsonStr(cc, L"temp_C", L"--");
                    parsed.feelsLikeC = ReadJsonStr(cc, L"FeelsLikeC", parsed.tempC);
                    parsed.humidity = ReadJsonStr(cc, L"humidity", L"--") + L"%";
                    const int code = _wtoi(ReadJsonStr(cc, L"weatherCode", L"116").c_str());
                    parsed.iconKind = ClassifyWeatherCode(code);
                    std::wstring desc = FirstArrayObjValue(cc, L"lang_zh-cn", L"value");
                    if (desc.empty()) desc = FirstArrayObjValue(cc, L"weatherDesc", L"value");
                    if (!desc.empty()) parsed.condition = desc;
                    parsed.loaded = true;
                }
            }
            if (root.HasKey(L"nearest_area") &&
                root.Lookup(L"nearest_area").ValueType() == JsonValueType::Array) {
                const auto naArr = root.Lookup(L"nearest_area").GetArray();
                if (naArr.Size() > 0 && naArr.GetAt(0).ValueType() == JsonValueType::Object) {
                    const std::wstring area =
                        FirstArrayObjValue(naArr.GetAt(0).GetObject(), L"areaName", L"value");
                    if (!area.empty()) parsed.city = area;
                }
            }
            if (!city.empty()) parsed.city = city;
            if (root.HasKey(L"weather") && root.Lookup(L"weather").ValueType() == JsonValueType::Array) {
                const auto wArr = root.Lookup(L"weather").GetArray();
                if (wArr.Size() > 0 && wArr.GetAt(0).ValueType() == JsonValueType::Object) {
                    const auto day0 = wArr.GetAt(0).GetObject();
                    const std::wstring hi = ReadJsonStr(day0, L"maxtempC", L"--");
                    const std::wstring lo = ReadJsonStr(day0, L"mintempC", L"--");
                    parsed.highLow = lo + L"° / " + hi + L"°";
                }
            }
        }
    }

    if (state->shuttingDown.load()) return;
    std::lock_guard<std::mutex> lock(state->mutex);
    if (parsed.loaded) {
        state->snap = std::move(parsed);
        state->lastCity = city;
        state->lastFetch = std::chrono::steady_clock::now();
    } else {
        state->snap.loading = false;
        if (!city.empty()) state->snap.city = city;
        if (!state->snap.loaded) {
            state->snap.condition = L"离线（点击刷新）";
        }
    }
}

WeatherSnapshot WeatherService::Snapshot() const {
    if (!m_state) return {};
    std::lock_guard<std::mutex> lock(m_state->mutex);
    return m_state->snap;
}
