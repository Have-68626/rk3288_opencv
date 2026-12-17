#pragma once

// Open-Meteo 天气抓取适配器（A2-2）。
// 联网仅通过注入的 HttpGetFn（默认 WinHTTP / libcurl GET）；网络失败保留最近一次成功缓存，
// monotonicAgeSec() 基于 std::chrono::steady_clock 单调累计（零墙钟逻辑依赖）。
// 生成的卡片为 FeedCardEnvelope（card_type=weather，visibility=public_lockscreen）。

#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

#include "AssistantStore.h"

namespace vf_service {

class WeatherFetcher {
public:
    using HttpGetFn = std::function<bool(const std::string& url, std::string& bodyOut, std::string& errOut)>;
    using MonotonicClockFn = std::function<std::chrono::steady_clock::time_point()>;

    // httpGet 为空时使用默认 WinHTTP（Windows）/ libcurl（Linux）GET 实现。
    explicit WeatherFetcher(HttpGetFn httpGet = HttpGetFn{});
    void setMonotonicClockForTesting(MonotonicClockFn clock);

    static std::string buildForecastUrl(double lat, double lon);

    // 抓取并解析 Open-Meteo current JSON，成功时更新缓存并写入 cardOut；
    // 失败时保留旧缓存（不修改 monotonicAgeSec 的计时起点）。
    bool fetchOnce(double lat, double lon, const std::string& cityLabel, FeedCardEnvelope& cardOut,
                   std::string& errOut);

    // 距最近一次成功抓取的单调老化秒数；尚无缓存返回 -1。
    std::int64_t monotonicAgeSec() const;
    bool getCachedCard(FeedCardEnvelope& out) const;

private:
    HttpGetFn httpGet_;
    MonotonicClockFn clock_;
    mutable std::mutex mu_;
    bool hasCache_ = false;
    FeedCardEnvelope cached_;
    std::chrono::steady_clock::time_point lastSuccess_{};
    std::uint64_t docRevCounter_ = 0;
};

}  // namespace vf_service
