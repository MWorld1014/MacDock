#pragma once

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

struct WeatherHourlySlot {
    std::wstring hourLabel;  // 如 "现在" / "15时" / "16时"
    std::wstring tempC;      // 如 "22"
    int iconKind = 1;        // 0=晴, 1=多云, 2=雨, 3=雪, 4=雷阵雨
    bool isDay = true;
};

struct WeatherCityMatch {
    std::wstring displayName;  // 中文标准名，如 "杭州"
    std::wstring province;     // 省份/国家，如 "浙江" / "日本"
    double lat = 0.0;
    double lon = 0.0;
};

struct WeatherSnapshot {
    bool loaded = false;
    bool loading = false;
    bool isDay = true;
    bool isAutoLocation = true;
    std::wstring city = L"本地天气";
    std::wstring condition = L"多云";
    std::wstring tempC = L"--";
    std::wstring feelsLikeC = L"--";
    std::wstring tempHighC = L"--";
    std::wstring tempLowC = L"--";
    std::wstring highLow = L"最高 --° 最低 --°";
    std::wstring humidity = L"--%";
    std::wstring windKmh = L"--";
    int iconKind = 1;  // 0=晴, 1=多云, 2=雨, 3=雪, 4=雷阵雨
    std::vector<WeatherHourlySlot> hourly;
};

// 异步多源精准天气服务：
// 1. 自动定位：Windows 系统定位 (Geolocator) -> 百度企服国内直连区县 IP 定位 -> 太平洋直连 IP 定位 -> ip-api / ipwho.is；
// 2. 城市解析：内置中国地级市+全球热门城市静态坐标表 (0ms 命中防同名漂移) + Open-Meteo 多候选省/国校验地理编码；
// 3. 实时与逐时预报：Open-Meteo 实时温湿度/昼夜/6 小时逐时预报 + wttr.in 兜底；支持并发切城排队不丢请求。
class WeatherService {
public:
    WeatherService();
    ~WeatherService();

    void RequestRefresh(const std::wstring& city, bool force = false);
    WeatherSnapshot Snapshot() const;

    // 静态内置城市库检索（供设置页/组件搜索建议与单测使用，支持中文、简称、拼音/英文）
    static bool LookupBuiltInCity(const std::wstring& query, WeatherCityMatch& outMatch,
                                  const std::wstring& provinceHint = L"");
    static std::vector<WeatherCityMatch> SearchBuiltInCities(const std::wstring& query, size_t maxCount = 6);

private:
    struct SharedState {
        mutable std::mutex mutex;
        WeatherSnapshot snap;
        std::wstring lastCity;
        std::chrono::steady_clock::time_point lastFetch{};
        bool hasPending = false;
        std::wstring pendingCity;
        bool pendingForce = false;
        std::atomic<bool> fetching{false};
        std::atomic<bool> shuttingDown{false};
    };

    static void FetchWorker(const std::shared_ptr<SharedState>& state, std::wstring city);

    std::shared_ptr<SharedState> m_state;
};
