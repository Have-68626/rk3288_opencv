#include "vf_service/WeatherFetcher.h"

#include "vf_service/JsonLite.h"

#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")
#else
#include <curl/curl.h>
#endif

#include <cmath>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <utility>

namespace vf_service {
namespace {

constexpr int kHttpTimeoutMs = 10000;
constexpr std::size_t kMaxHttpResponseBytes = 1024 * 1024;
constexpr int kWeatherTtlSec = 900;

const char* weatherCodeText(int code) {
    switch (code) {
        case 0: return "晴";
        case 1: return "晴间多云";
        case 2: return "多云";
        case 3: return "阴";
        case 45:
        case 48: return "雾";
        case 51:
        case 53:
        case 55:
        case 56:
        case 57: return "毛毛雨";
        case 61:
        case 63:
        case 65:
        case 66:
        case 67: return "雨";
        case 71:
        case 73:
        case 75:
        case 77: return "雪";
        case 80:
        case 81:
        case 82: return "阵雨";
        case 85:
        case 86: return "阵雪";
        case 95:
        case 96:
        case 99: return "雷暴";
        default: return "未知天气";
    }
}

#ifdef _WIN32

std::wstring wFromUtf8(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// WinHTTP 句柄 RAII（与 HttpFacesPoster 同模式）：裸 WinHttpOpen/Connect/OpenRequest 只在类作用域工厂内出现。
struct WinHttpHandleGuard {
    HINTERNET h = nullptr;
    explicit WinHttpHandleGuard(HINTERNET h_ = nullptr) noexcept : h(h_) {}
    ~WinHttpHandleGuard() {
        if (h) WinHttpCloseHandle(h);
    }
    WinHttpHandleGuard(const WinHttpHandleGuard&) = delete;
    WinHttpHandleGuard& operator=(const WinHttpHandleGuard&) = delete;
    HINTERNET get() const noexcept { return h; }
    explicit operator bool() const noexcept { return h != nullptr; }

    static WinHttpHandleGuard session(const wchar_t* agent) {
        return WinHttpHandleGuard(WinHttpOpen(agent, WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME,
                                              WINHTTP_NO_PROXY_BYPASS, 0));
    }
    static WinHttpHandleGuard connect(HINTERNET sessionHandle, const std::wstring& hostUtf16, INTERNET_PORT port) {
        return WinHttpHandleGuard(WinHttpConnect(sessionHandle, hostUtf16.c_str(), port, 0));
    }
    static WinHttpHandleGuard openRequest(HINTERNET connection, const wchar_t* verb, const std::wstring& targetUtf16,
                                          DWORD flags) {
        return WinHttpHandleGuard(WinHttpOpenRequest(connection, verb, targetUtf16.c_str(), nullptr,
                                                     WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    }
};

bool defaultHttpGet(const std::string& urlUtf8, std::string& bodyOut, std::string& errOut) {
    bodyOut.clear();
    errOut.clear();
    const std::wstring url = wFromUtf8(urlUtf8);
    if (url.empty()) {
        errOut = "invalid_url";
        return false;
    }
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {};
    wchar_t path[2048] = {};
    wchar_t extra[2048] = {};
    uc.lpszHostName = host;
    uc.dwHostNameLength = static_cast<DWORD>(std::size(host));
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = static_cast<DWORD>(std::size(path));
    uc.lpszExtraInfo = extra;
    uc.dwExtraInfoLength = static_cast<DWORD>(std::size(extra));
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc) || uc.dwHostNameLength == 0) {
        errOut = "url_parse_failed";
        return false;
    }
    const bool secure = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    std::wstring target(path, uc.dwUrlPathLength);
    if (uc.dwExtraInfoLength > 0) {
        std::wstring extraW(uc.lpszExtraInfo, uc.dwExtraInfoLength);
        if (!extraW.empty() && extraW[0] != L'?') target += L'?';
        target += extraW;
    }

    WinHttpHandleGuard sessGuard = WinHttpHandleGuard::session(L"rk_assistant_weather/1.0");
    if (!sessGuard) {
        errOut = "winhttp_open_failed";
        return false;
    }
    WinHttpSetTimeouts(sessGuard.get(), kHttpTimeoutMs, kHttpTimeoutMs, kHttpTimeoutMs, kHttpTimeoutMs);
    WinHttpHandleGuard connGuard =
        WinHttpHandleGuard::connect(sessGuard.get(), std::wstring(host, uc.dwHostNameLength), uc.nPort);
    if (!connGuard) {
        errOut = "winhttp_connect_failed";
        return false;
    }
    WinHttpHandleGuard reqGuard = WinHttpHandleGuard::openRequest(
        connGuard.get(), L"GET", target, secure ? WINHTTP_FLAG_SECURE : 0);
    if (!reqGuard) {
        errOut = "winhttp_open_request_failed";
        return false;
    }
    BOOL ok = WinHttpSendRequest(reqGuard.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    if (ok) ok = WinHttpReceiveResponse(reqGuard.get(), nullptr);
    if (!ok) {
        errOut = "winhttp_request_failed";
        return false;
    }
    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    if (WinHttpQueryHeaders(reqGuard.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX)) {
        if (status < 200 || status >= 300) {
            errOut = "http_status_" + std::to_string(status);
            return false;
        }
    }
    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(reqGuard.get(), &avail)) {
            errOut = "winhttp_query_data_failed";
            return false;
        }
        if (avail == 0) break;
        std::string chunk(avail, '\0');
        DWORD readBytes = 0;
        if (!WinHttpReadData(reqGuard.get(), chunk.data(), avail, &readBytes)) {
            errOut = "winhttp_read_failed";
            return false;
        }
        if (bodyOut.size() + readBytes > kMaxHttpResponseBytes) {
            errOut = "response_too_large";
            bodyOut.clear();
            return false;
        }
        bodyOut.append(chunk.data(), readBytes);
    }
    return true;
}

#else

struct CurlEasyGuard {
    CURL* h = nullptr;
    explicit CurlEasyGuard(CURL* h_ = nullptr) noexcept : h(h_) {}
    ~CurlEasyGuard() {
        if (h) curl_easy_cleanup(h);
    }
    CurlEasyGuard(const CurlEasyGuard&) = delete;
    CurlEasyGuard& operator=(const CurlEasyGuard&) = delete;
    CURL* get() const noexcept { return h; }
    explicit operator bool() const noexcept { return h != nullptr; }
    static CurlEasyGuard init() { return CurlEasyGuard(curl_easy_init()); }
};

std::size_t appendBody(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    const std::size_t total = size * nmemb;
    if (out->size() + total > kMaxHttpResponseBytes) return 0;
    out->append(ptr, total);
    return total;
}

std::once_flag g_curlOnce;

bool defaultHttpGet(const std::string& urlUtf8, std::string& bodyOut, std::string& errOut) {
    bodyOut.clear();
    errOut.clear();
    if (urlUtf8.empty()) {
        errOut = "invalid_url";
        return false;
    }
    std::call_once(g_curlOnce, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
    CurlEasyGuard h = CurlEasyGuard::init();
    if (!h) {
        errOut = "curl_init_failed";
        return false;
    }
    curl_easy_setopt(h.get(), CURLOPT_URL, urlUtf8.c_str());
    curl_easy_setopt(h.get(), CURLOPT_HTTPGET, 1L);
    curl_easy_setopt(h.get(), CURLOPT_NOPROXY, "*");
    curl_easy_setopt(h.get(), CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(kHttpTimeoutMs));
    curl_easy_setopt(h.get(), CURLOPT_TIMEOUT_MS, static_cast<long>(kHttpTimeoutMs));
    curl_easy_setopt(h.get(), CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(h.get(), CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(h.get(), CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(h.get(), CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(h.get(), CURLOPT_WRITEFUNCTION, appendBody);
    curl_easy_setopt(h.get(), CURLOPT_WRITEDATA, &bodyOut);
    const CURLcode rc = curl_easy_perform(h.get());
    long status = 0;
    curl_easy_getinfo(h.get(), CURLINFO_RESPONSE_CODE, &status);
    if (rc != CURLE_OK) {
        errOut = "curl_error";
        bodyOut.clear();
        return false;
    }
    if (status < 200 || status >= 300) {
        errOut = "http_status_" + std::to_string(status);
        bodyOut.clear();
        return false;
    }
    return true;
}

#endif

double numberField(const JsonValue& obj, const char* key, bool& found) {
    const JsonValue* v = obj.find(key);
    if (v && v->isNumber()) {
        found = true;
        return v->n;
    }
    found = false;
    return 0.0;
}

}  // namespace

WeatherFetcher::WeatherFetcher(HttpGetFn httpGet)
    : httpGet_(std::move(httpGet)) {
    if (!httpGet_) httpGet_ = defaultHttpGet;
}

void WeatherFetcher::setMonotonicClockForTesting(MonotonicClockFn clock) {
    std::lock_guard<std::mutex> lock(mu_);
    clock_ = std::move(clock);
}

std::string WeatherFetcher::buildForecastUrl(double lat, double lon) {
    std::ostringstream ss;
    ss << std::fixed << std::setprecision(4);
    ss << "https://api.open-meteo.com/v1/forecast?latitude=" << lat << "&longitude=" << lon
       << "&current=temperature_2m,apparent_temperature,relative_humidity_2m,weather_code,wind_speed_10m"
       << "&hourly=precipitation_probability&forecast_days=1&timezone=auto";
    return ss.str();
}

bool WeatherFetcher::fetchOnce(double lat, double lon, const std::string& cityLabel, FeedCardEnvelope& cardOut,
                               std::string& errOut) {
    errOut.clear();
    HttpGetFn get;
    MonotonicClockFn clk;
    {
        std::lock_guard<std::mutex> lock(mu_);
        get = httpGet_;
        clk = clock_;
    }
    if (!get) {
        errOut = "no_http_get";
        return false;
    }
    const std::string url = buildForecastUrl(lat, lon);
    std::string body;
    if (!get(url, body, errOut)) {
        if (errOut.empty()) errOut = "http_get_failed";
        return false;  // 保留旧缓存
    }

    JsonValue root;
    std::string parseErr;
    if (!parseJson(body, root, parseErr) || !root.isObject()) {
        errOut = "invalid_weather_json";
        return false;
    }
    const JsonValue* current = root.find("current");
    if (!current || !current->isObject()) {
        errOut = "missing_current";
        return false;
    }
    bool hasTemp = false;
    const double temperature = numberField(*current, "temperature_2m", hasTemp);
    if (!hasTemp) {
        errOut = "missing_temperature";
        return false;
    }
    bool hasApparent = false;
    const double apparent = numberField(*current, "apparent_temperature", hasApparent);
    bool hasHumidity = false;
    const double humidity = numberField(*current, "relative_humidity_2m", hasHumidity);
    bool hasCode = false;
    const double weatherCodeNum = numberField(*current, "weather_code", hasCode);
    const int weatherCode = hasCode ? static_cast<int>(std::llround(weatherCodeNum)) : 0;
    bool hasWind = false;
    const double windSpeed = numberField(*current, "wind_speed_10m", hasWind);

    double precipitationProbability = 0.0;
    bool hasProb = false;
    precipitationProbability = numberField(*current, "precipitation_probability", hasProb);
    if (!hasProb) {
        // Open-Meteo 将降水概率放在 hourly 数组；取首个小时值作为当日参考。
        if (const JsonValue* hourly = root.find("hourly"); hourly && hourly->isObject()) {
            if (const JsonValue* arr = hourly->find("precipitation_probability");
                arr && arr->isArray() && !arr->a.empty() && arr->a[0].isNumber()) {
                precipitationProbability = arr->a[0].n;
                hasProb = true;
            }
        }
    }

    const char* text = weatherCodeText(weatherCode);

    JsonValue payload = JsonValue::makeObject();
    payload.o["city"] = JsonValue::makeString(cityLabel);
    payload.o["temperature"] = JsonValue::makeNumber(temperature);
    payload.o["apparentTemperature"] = JsonValue::makeNumber(hasApparent ? apparent : temperature);
    payload.o["humidity"] = JsonValue::makeNumber(hasHumidity ? humidity : 0.0);
    payload.o["precipitationProbability"] = JsonValue::makeNumber(precipitationProbability);
    payload.o["weatherCode"] = JsonValue::makeNumber(static_cast<double>(weatherCode));
    payload.o["weatherText"] = JsonValue::makeString(text);
    payload.o["windSpeed"] = JsonValue::makeNumber(hasWind ? windSpeed : 0.0);

    FeedCardEnvelope card;
    card.cardId = "weather:" + (cityLabel.empty() ? std::string("default") : cityLabel);
    card.cardType = "weather";
    card.source = "builtin.weather";
    card.visibility = "public_lockscreen";
    card.priority = 50;
    card.ttlSec = kWeatherTtlSec;
    card.issuedUtcMs = static_cast<std::int64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count());
    card.title = "今日天气" + (cityLabel.empty() ? std::string() : " · " + cityLabel);
    {
        std::ostringstream ss;
        ss << std::fixed << std::setprecision(1);
        ss << temperature << "°C " << text << " · 体感 " << (hasApparent ? apparent : temperature) << "°C · 降水概率 "
           << static_cast<int>(std::llround(precipitationProbability)) << "%";
        card.summary = ss.str();
    }
    card.payloadJson = toJsonString(payload);

    const auto now = clk ? clk() : std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lock(mu_);
        card.docRev = ++docRevCounter_;
        cached_ = card;
        hasCache_ = true;
        lastSuccess_ = now;
    }
    cardOut = std::move(card);
    return true;
}

std::int64_t WeatherFetcher::monotonicAgeSec() const {
    std::lock_guard<std::mutex> lock(mu_);
    if (!hasCache_) return -1;
    const auto now = clock_ ? clock_() : std::chrono::steady_clock::now();
    const auto age = std::chrono::duration_cast<std::chrono::seconds>(now - lastSuccess_).count();
    return age < 0 ? 0 : static_cast<std::int64_t>(age);
}

bool WeatherFetcher::getCachedCard(FeedCardEnvelope& out) const {
    std::lock_guard<std::mutex> lock(mu_);
    if (!hasCache_) return false;
    out = cached_;
    return true;
}

}  // namespace vf_service
