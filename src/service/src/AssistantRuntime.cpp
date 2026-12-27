#include "vf_service/AssistantRuntime.h"

#include "vf_service/EventLogger.h"
#include "vf_service/HttpFacesServer.h"
#include "vf_service/JsonLite.h"
#include "vf_service/WinConfig.h"
#include "vf_service/WinCrypto.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <system_error>
#include <utility>

namespace vf_service {
namespace {

// 后台刷新周期：60s 足以在跨日或节假日表更新后及时刷新公开卡片，同时避免频繁读盘。
constexpr auto kHolidayRefreshInterval = std::chrono::seconds(60);
// 天气刷新周期：仅在显式配置合法坐标时才启用（D-03 默认离线），10 分钟对当前天气足够。
constexpr auto kWeatherRefreshInterval = std::chrono::minutes(10);
// 失败事件限频窗口：持续失败时避免每周期刷屏事件日志。
constexpr auto kFailureLogInterval = std::chrono::minutes(10);

constexpr const char* kHolidayCardId = "holiday:today";
constexpr const char* kHolidayCardType = "holiday";
constexpr const char* kHolidaySource = "builtin.holiday";
constexpr const char* kHolidayTitle = "节假日";
constexpr int kHolidayCardPriority = 50;
constexpr int kHolidayCardTtlSec = 3600;
constexpr const char* kHolidayTableFile = "holidays_sample.json";

bool isValidNodeId(const std::string& id) {
    if (id.empty() || id.size() > 64) return false;
    for (const unsigned char ch : id) {
        if (!(std::isalnum(ch) != 0 || ch == '_' || ch == '.' || ch == '-')) return false;
    }
    return true;
}

bool readTextFile(const std::filesystem::path& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    if (!in.good() && !in.eof()) return false;
    out = ss.str();
    return true;
}

bool parsePinEnvelopeJson(const JsonValue& obj, PinKdfEnvelope& out) {
    if (!obj.isObject()) return false;
    const JsonValue* version = obj.find("version");
    const JsonValue* kdf = obj.find("kdf");
    const JsonValue* iterations = obj.find("iterations");
    const JsonValue* salt = obj.find("saltB64");
    const JsonValue* hash = obj.find("hashB64");
    if (!version || !version->isNumber() || !std::isfinite(version->n) || version->n < 1.0 ||
        version->n != std::floor(version->n) || version->n > 9007199254740991.0) {
        return false;
    }
    if (!kdf || !kdf->isString()) return false;
    if (!iterations || !iterations->isNumber() || !std::isfinite(iterations->n) || iterations->n < 0.0 ||
        iterations->n > 4294967295.0 || iterations->n != std::floor(iterations->n)) {
        return false;
    }
    if (!salt || !salt->isString() || !hash || !hash->isString()) return false;
    PinKdfEnvelope env;
    env.version = static_cast<std::uint64_t>(version->n);
    env.kdf = kdf->s;
    env.iterations = static_cast<std::uint32_t>(iterations->n);
    env.saltB64 = salt->s;
    env.hashB64 = hash->s;
    env.isEmergency = true;
    // 与 AssistantStore::isValidPinEnvelope 等价的前置校验：配对文件中的保底 PIN 信封
    // 不合法时整份配对 fail-closed，绝不先安装 serverId/PSK。
    if (env.kdf != "pbkdf2-hmac-sha256") return false;
    if (env.iterations < kMinPinPbkdf2Iterations || env.iterations > kMaxPinPbkdf2Iterations) return false;
    if (env.saltB64.empty() || env.hashB64.empty()) return false;
    CryptoBytes saltBytes;
    CryptoBytes hashBytes;
    if (!base64Decode(env.saltB64, saltBytes) || !base64Decode(env.hashB64, hashBytes)) return false;
    if (saltBytes.empty() || hashBytes.size() != 32) return false;
    out = std::move(env);
    return true;
}

// Howard Hinnant 的 civil_from_days：纯算术换算 UTC 日序为公历年月日（不依赖进程本地时区）。
void civilFromDays(std::int64_t z, int& yearOut, int& monthOut, int& dayOut) {
    z += 719468;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const std::int64_t y = static_cast<std::int64_t>(yoe) + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    const unsigned d = doy - (153 * mp + 2) / 5 + 1;
    const unsigned m = mp < 10 ? mp + 3 : mp - 9;
    yearOut = static_cast<int>(y + (m <= 2 ? 1 : 0));
    monthOut = static_cast<int>(m);
    dayOut = static_cast<int>(d);
}

std::string pad2(int v) {
    return (v < 10 ? "0" : "") + std::to_string(v);
}

std::string trimAscii(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

bool parseFiniteDouble(const std::string& text, double& out) {
    const std::string trimmed = trimAscii(text);
    if (trimmed.empty()) return false;
    char* end = nullptr;
    errno = 0;
    const double value = std::strtod(trimmed.c_str(), &end);
    if (end == trimmed.c_str() || *end != '\0' || errno == ERANGE || !std::isfinite(value)) return false;
    out = value;
    return true;
}

std::string envUtf8(const wchar_t* name) {
    return utf8FromWide(getEnvW(name));
}

}  // namespace

AssistantRuntime::AssistantRuntime() = default;

AssistantRuntime::~AssistantRuntime() {
    stop();
}

bool AssistantRuntime::initialize(const std::filesystem::path& dataDir, const std::filesystem::path& exeDir,
                                  EventLogger& events) {
    events_ = &events;
    if (dataDir.empty()) return false;
    dataDir_ = dataDir;
    exeDir_ = exeDir;
    try {
        // Token 注册表：文件不存在视为空表（load 返回 true）；解析失败 fail-closed（不注入）。
        tokens_ = std::make_unique<ScopedTokenRegistry>(dataDir_ / "scoped_tokens.txt");
        std::string err;
        if (tokens_->load(&err)) {
            tokensReady_ = true;
        } else {
            tokensReady_ = false;
            if (events_) events_->append("assistant_tokens_init_failed", "code=" + (err.empty() ? "unknown" : err));
        }

        // 助手存储：文件不存在视为空存储；损坏/不可读时 fail-closed（HTTP 助手端点返回 503）。
        store_ = std::make_unique<AssistantStore>(dataDir_ / "assistant_store.json");
        err.clear();
        if (store_->load(&err)) {
            storeReady_ = true;
        } else {
            storeReady_ = false;
            if (events_) events_->append("assistant_store_init_failed", "code=" + (err.empty() ? "unknown" : err));
        }

        // 配对文件解析失败只记录脱敏错误码，绝不记录 PSK/PIN/文件内容。
        loadPairing();

        // 天气城市配置属 Phase 1 延期项（D-03）：默认不发起任何网络请求，仅显式合法坐标才启用。
        double lat = 0.0;
        double lon = 0.0;
        const bool hasLat = parseFiniteDouble(envUtf8(L"VF_ASSISTANT_WEATHER_LAT"), lat);
        const bool hasLon = parseFiniteDouble(envUtf8(L"VF_ASSISTANT_WEATHER_LON"), lon);
        if (hasLat && hasLon && lat >= -90.0 && lat <= 90.0 && lon >= -180.0 && lon <= 180.0) {
            weatherConfigured_ = true;
            weatherLat_ = lat;
            weatherLon_ = lon;
            weatherCity_ = envUtf8(L"VF_ASSISTANT_WEATHER_CITY");
        } else {
            weatherConfigured_ = false;
            if (events_) {
                events_->append("assistant_weather_unconfigured", "code=weather_coordinates_not_configured");
            }
        }

        initialized_ = true;
        return true;
    } catch (...) {
        // 任何意外异常均转换为初始化失败（由入口记录 assistant_runtime_init_failed），不阻断主服务。
        storeReady_ = false;
        tokensReady_ = false;
        initialized_ = false;
        return false;
    }
}

void AssistantRuntime::loadPairing() {
    auto logInvalid = [this](const char* code) {
        if (events_) events_->append("assistant_pairing_invalid", std::string("code=") + code);
    };

    std::filesystem::path pairingPath;
    std::vector<std::filesystem::path> candidates;
    if (!dataDir_.empty()) candidates.push_back(dataDir_ / "laptop_assistant_pairing.json");
    if (!exeDir_.empty()) candidates.push_back(exeDir_ / "laptop_assistant_pairing.json");
    for (const auto& candidate : candidates) {
        std::error_code ec;
        if (std::filesystem::exists(candidate, ec) && !ec) {
            pairingPath = candidate;
            break;
        }
    }
    if (pairingPath.empty()) {
        if (events_) events_->append("assistant_pairing_missing", "code=not_found");
        return;
    }

    std::string text;
    if (!readTextFile(pairingPath, text)) {
        logInvalid("read_failed");
        return;
    }
    JsonValue root;
    std::string parseErr;
    if (!parseJson(text, root, parseErr) || !root.isObject()) {
        logInvalid("invalid_json");
        return;
    }
    if (const JsonValue* version = root.find("version")) {
        if (!version->isNumber() || !std::isfinite(version->n) || version->n != 1.0) {
            logInvalid("unsupported_version");
            return;
        }
    }

    std::string serverId = "laptop";
    if (const JsonValue* sid = root.find("serverId")) {
        if (!sid->isString() || !isValidNodeId(sid->s)) {
            logInvalid("invalid_server_id");
            return;
        }
        serverId = sid->s;
    }

    const JsonValue* psk = root.find("psk");
    if (!psk || !psk->isObject()) {
        logInvalid("missing_psk");
        return;
    }
    const JsonValue* keyA = psk->find("laptop-node_a");
    const JsonValue* keyB = psk->find("laptop-node_b");
    const JsonValue* keyAB = psk->find("node_a-node_b");
    // node_a-node_b 仅校验存在性（不用于笔记本端），避免缺键的残缺配对文件被接受。
    if (!keyA || !keyB || !keyAB) {
        logInvalid("missing_psk_entry");
        return;
    }
    if (!keyA->isString() || !keyB->isString()) {
        logInvalid("invalid_psk_type");
        return;
    }

    std::vector<AssistantWsHub::PeerConfig> peers;
    const struct {
        const std::string nodeId;
        const JsonValue* value;
    } entries[] = {
        {"node_a", keyA},
        {"node_b", keyB},
    };
    for (const auto& entry : entries) {
        if (entry.value->s.empty()) {
            logInvalid("empty_psk");
            return;
        }
        CryptoBytes decoded;
        if (!base64Decode(entry.value->s, decoded)) {
            logInvalid("invalid_psk_base64");
            return;
        }
        if (decoded.size() != 32) {
            logInvalid("invalid_psk_length");
            return;
        }
        AssistantWsHub::PeerConfig peer;
        peer.nodeId = entry.nodeId;
        peer.pairKey32 = std::move(decoded);
        peers.push_back(std::move(peer));
    }

    bool hasEmergencyPin = false;
    PinKdfEnvelope emergencyPin;
    if (const JsonValue* pinJson = root.find("emergencyPin")) {
        if (!parsePinEnvelopeJson(*pinJson, emergencyPin)) {
            logInvalid("invalid_emergency_pin");
            return;
        }
        hasEmergencyPin = true;
    }

    // 全部校验通过后才安装到 WS 枢纽（整份配对原子生效；失败不设置任何密钥）。
    wsHub_.setServerId(serverId);
    wsHub_.setPairKeys(std::move(peers));

    // 配对文件 EMPTY/非法时已提前返回：错误码只记录固定枚举，不含任何密钥/信封内容。
    if (hasEmergencyPin && storeReady_ && store_) {
        applyEmergencyPin(emergencyPin);
    }
}

void AssistantRuntime::applyEmergencyPin(const PinKdfEnvelope& env) {
    PinKdfEnvelope existing;
    if (!store_->getEmergencyPin(existing)) {
        std::string err;
        if (!store_->setEmergencyPinAtomic(env, &err) && events_) {
            events_->append("assistant_pairing_pin_persist_failed", "code=" + (err.empty() ? "unknown" : err));
        }
        return;
    }
    if (env.version > existing.version) {
        std::string err;
        if (!store_->setEmergencyPinAtomic(env, &err) && events_) {
            events_->append("assistant_pairing_pin_persist_failed", "code=" + (err.empty() ? "unknown" : err));
        }
        return;
    }
    if (env.version == existing.version) {
        const bool identical = env.kdf == existing.kdf && env.iterations == existing.iterations &&
                               env.saltB64 == existing.saltB64 && env.hashB64 == existing.hashB64;
        if (!identical && events_) events_->append("assistant_pairing_pin_conflict", "code=pin_version_conflict");
        return;
    }
    if (events_) events_->append("assistant_pairing_pin_ignored_older", "code=pin_version_older");
}

void AssistantRuntime::attachToHttpServer(HttpFacesServer& http) {
    if (tokensReady_ && tokens_) http.setScopedTokenRegistry(tokens_.get());
    if (storeReady_ && store_) http.setAssistantStore(store_.get());
    http.setAssistantWsHub(&wsHub_);
    http.setAssistantWeatherFetcher(&weatherFetcher_);
    http.setWsAssistantSessionHandler([this](std::uintptr_t sock, const HttpFacesServer::HttpRequest& req) {
        wsHub_.handleUpgrade(sock, req);
    });
}

bool AssistantRuntime::shouldLogRateLimited(std::chrono::steady_clock::time_point& last) {
    const auto now = std::chrono::steady_clock::now();
    if (last.time_since_epoch().count() == 0 || now - last >= kFailureLogInterval) {
        last = now;
        return true;
    }
    return false;
}

void AssistantRuntime::refreshHolidayOnce() {
    std::filesystem::path tablePath;
    std::vector<std::filesystem::path> candidates;
    if (!exeDir_.empty()) {
        candidates.push_back(exeDir_ / "config" / kHolidayTableFile);
        candidates.push_back(exeDir_ / kHolidayTableFile);
    }
    if (!dataDir_.empty()) {
        candidates.push_back(dataDir_ / "config" / kHolidayTableFile);
        candidates.push_back(dataDir_ / kHolidayTableFile);
    }
    for (const auto& candidate : candidates) {
        std::error_code ec;
        if (std::filesystem::exists(candidate, ec) && !ec) {
            tablePath = candidate;
            break;
        }
    }

    std::string err;
    bool loaded = false;
    if (tablePath.empty()) {
        err = "not_found";
    } else {
        loaded = holidayLoader_.loadFromFile(tablePath, err);
    }
    if (!loaded) {
        // 同一失败连续出现只记一次事件；下个周期继续重试，不拖垮线程或服务。
        if (!holidayLoadFailureLogged_) {
            if (events_) {
                events_->append("assistant_holiday_load_failed", "code=" + (err.empty() ? "unknown" : err));
            }
            holidayLoadFailureLogged_ = true;
        }
        return;
    }
    holidayLoadFailureLogged_ = false;

    // 按 UTC+8 计算"今天"（纯算术换算，不依赖进程本地时区）。
    const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::system_clock::now().time_since_epoch())
                           .count();
    const std::int64_t shifted = static_cast<std::int64_t>(nowMs) + 8LL * 3600LL * 1000LL;
    std::int64_t days = shifted / 86400000LL;
    if (shifted % 86400000LL < 0) --days;
    int year = 0;
    int month = 0;
    int day = 0;
    civilFromDays(days, year, month, day);
    const HolidayEvaluation ev = holidayLoader_.evaluateDate(year, month, day);

    const std::string dateStr = std::to_string(year) + "-" + pad2(month) + "-" + pad2(day);
    std::string summary = "今日：" + (ev.dayName.empty() ? std::string("工作日") : ev.dayName);
    if (!ev.nextHolidayName.empty() && ev.daysUntilNext >= 0) {
        summary += "；距" + ev.nextHolidayName + " " + std::to_string(ev.daysUntilNext) + " 天";
    }
    if (ev.tableExpired) summary += "；节假日表未覆盖今年";

    JsonValue payload = JsonValue::makeObject();
    payload.o["date"] = JsonValue::makeString(dateStr);
    payload.o["dayTag"] = JsonValue::makeString(ev.dayTag);
    payload.o["dayName"] = JsonValue::makeString(ev.dayName);
    payload.o["nextHolidayName"] = JsonValue::makeString(ev.nextHolidayName);
    payload.o["daysUntilNext"] = JsonValue::makeNumber(static_cast<double>(ev.daysUntilNext));
    payload.o["tableExpired"] = JsonValue::makeBool(ev.tableExpired);

    FeedCardEnvelope card;
    card.cardId = kHolidayCardId;
    card.cardType = kHolidayCardType;
    card.source = kHolidaySource;
    card.visibility = "public_lockscreen";
    card.priority = kHolidayCardPriority;
    card.ttlSec = kHolidayCardTtlSec;
    card.issuedUtcMs = static_cast<std::int64_t>(nowMs);
    card.title = kHolidayTitle;
    card.summary = summary;
    card.payloadJson = toJsonString(payload, false);

    if (!storeReady_ || !store_) return;
    // 内容未变则跳过写入，避免每 60s 无谓落盘与 docRev 增长。
    for (const auto& existing : store_->listCards(true)) {
        if (existing.cardId == card.cardId && existing.title == card.title &&
            existing.summary == card.summary && existing.payloadJson == card.payloadJson) {
            return;
        }
    }
    FeedCardEnvelope saved;
    std::string saveErr;
    if (!store_->upsertCardAtomic(card, CardWriteContext{true, true}, saved, &saveErr)) {
        if (shouldLogRateLimited(lastHolidayPersistFailLog_) && events_) {
            events_->append("assistant_holiday_card_persist_failed",
                            "code=" + (saveErr.empty() ? "unknown" : saveErr));
        }
    }
}

void AssistantRuntime::refreshWeatherOnce() {
    if (!weatherConfigured_) return;
    // 存储不可用时直接跳过，避免发起不会被消费的网络请求。
    if (!storeReady_ || !store_) return;
    FeedCardEnvelope card;
    std::string err;
    if (!weatherFetcher_.fetchOnce(weatherLat_, weatherLon_, weatherCity_, card, err)) {
        if (shouldLogRateLimited(lastWeatherFetchFailLog_) && events_) {
            events_->append("assistant_weather_fetch_failed", "code=" + (err.empty() ? "unknown" : err));
        }
        return;
    }
    for (const auto& existing : store_->listCards(true)) {
        if (existing.cardId == card.cardId && existing.title == card.title &&
            existing.summary == card.summary && existing.payloadJson == card.payloadJson) {
            return;
        }
    }
    FeedCardEnvelope saved;
    std::string saveErr;
    if (!store_->upsertCardAtomic(card, CardWriteContext{true, true}, saved, &saveErr)) {
        if (shouldLogRateLimited(lastWeatherPersistFailLog_) && events_) {
            events_->append("assistant_weather_card_persist_failed",
                            "code=" + (saveErr.empty() ? "unknown" : saveErr));
        }
    }
}

void AssistantRuntime::refreshLoop() {
    const auto start = std::chrono::steady_clock::now();
    auto nextWeatherAt = start;  // 配置了坐标时首次周期立即抓取一次
    for (;;) {
        {
            std::lock_guard<std::mutex> lk(refreshMu_);
            if (stopRequested_) break;
        }
        refreshHolidayOnce();
        if (weatherConfigured_) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= nextWeatherAt) {
                refreshWeatherOnce();
                nextWeatherAt = std::chrono::steady_clock::now() + kWeatherRefreshInterval;
            }
        }
        std::unique_lock<std::mutex> lk(refreshMu_);
        if (refreshCv_.wait_for(lk, kHolidayRefreshInterval, [this] { return stopRequested_; })) break;
    }
}

void AssistantRuntime::startBackgroundRefresh() {
    if (!initialized_) return;
    {
        std::lock_guard<std::mutex> lk(refreshMu_);
        if (refreshStarted_) return;
        stopRequested_ = false;
        refreshStarted_ = true;
    }
    try {
        refreshThread_ = std::thread([this] { refreshLoop(); });
    } catch (...) {
        {
            std::lock_guard<std::mutex> lk(refreshMu_);
            refreshStarted_ = false;
        }
        if (events_) events_->append("assistant_refresh_start_failed", "code=thread_create_failed");
    }
}

void AssistantRuntime::stop() {
    {
        std::lock_guard<std::mutex> lk(refreshMu_);
        stopRequested_ = true;
    }
    refreshCv_.notify_all();
    if (refreshThread_.joinable()) refreshThread_.join();
    {
        std::lock_guard<std::mutex> lk(refreshMu_);
        refreshStarted_ = false;
    }
}

}  // namespace vf_service
