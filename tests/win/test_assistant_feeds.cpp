// A2-2：Open-Meteo 天气定时适配器与年度节假日/调休静态表加载器。
// 零联网确定性测试：WeatherFetcher 通过注入 HttpGetFn 与可控单调时钟驱动。

#include "vf_service/WeatherFetcher.h"
#include "vf_service/HolidayTableLoader.h"
#include "vf_service/JsonLite.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using namespace vf_service;

namespace {

std::filesystem::path writeTempFixture(const std::wstring& name, const std::string& content) {
    const auto base = std::filesystem::temp_directory_path() / L"rk3288_opencv_assistant_feed_tests";
    std::error_code ec;
    std::filesystem::create_directories(base, ec);
    const auto path = base / name;
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    ofs << content;
    return path;
}

std::string mockOpenMeteoJson(double temp, double apparent, int hum, double prob, int code, double wind) {
    return "{\"current\":{\"temperature_2m\":" + std::to_string(temp) +
           ",\"apparent_temperature\":" + std::to_string(apparent) +
           ",\"relative_humidity_2m\":" + std::to_string(hum) +
           ",\"precipitation_probability\":" + std::to_string(prob) +
           ",\"weather_code\":" + std::to_string(code) +
           ",\"wind_speed_10m\":" + std::to_string(wind) + "}}";
}

}  // namespace

// 首次成功解析 Open-Meteo 当前天气并生成公开锁屏卡片；后续网络失败保留旧缓存，
// monotonicAgeSec() 随单调时钟持续累计，再次成功则 docRev 递增且老化归零。
TEST(AssistantFeeds, WeatherFetcherParsesOpenMeteoAndRetainsStaleCacheOnFailure) {
    auto now = std::chrono::steady_clock::time_point{} + std::chrono::hours(1);
    std::vector<std::string> urls;
    int calls = 0;
    WeatherFetcher fetcher([&](const std::string& url, std::string& bodyOut, std::string& errOut) {
        urls.push_back(url);
        const int idx = calls++;
        if (idx == 0) {
            bodyOut = mockOpenMeteoJson(12.0, 10.1, 65, 20, 2, 8.9);
            return true;
        }
        if (idx == 3) {
            bodyOut = mockOpenMeteoJson(15.5, 14.0, 70, 10, 1, 5.0);
            return true;
        }
        errOut = "simulated_network_failure";
        return false;
    });
    fetcher.setMonotonicClockForTesting([&now] { return now; });

    EXPECT_EQ(fetcher.monotonicAgeSec(), -1);
    FeedCardEnvelope cachedBefore;
    EXPECT_FALSE(fetcher.getCachedCard(cachedBefore));

    FeedCardEnvelope card;
    std::string err;
    ASSERT_TRUE(fetcher.fetchOnce(39.9042, 116.4074, "北京", card, err)) << err;
    ASSERT_EQ(urls.size(), 1u);
    EXPECT_NE(urls[0].find("api.open-meteo.com"), std::string::npos) << urls[0];
    EXPECT_NE(urls[0].find("latitude=39.9042"), std::string::npos) << urls[0];
    EXPECT_NE(urls[0].find("longitude=116.4074"), std::string::npos) << urls[0];
    EXPECT_NE(urls[0].find("temperature_2m"), std::string::npos) << urls[0];

    EXPECT_EQ(card.cardType, "weather");
    EXPECT_EQ(card.source, "builtin.weather");
    EXPECT_EQ(card.visibility, "public_lockscreen");
    EXPECT_EQ(card.cardId.rfind("weather:", 0), 0u) << card.cardId;
    EXPECT_EQ(card.docRev, 1u);
    EXPECT_EQ(card.ttlSec, 900);
    EXPECT_GT(card.issuedUtcMs, 0);
    EXPECT_NE(card.title.find("北京"), std::string::npos) << card.title;
    EXPECT_NE(card.summary.find("12.0°C"), std::string::npos) << card.summary;
    EXPECT_NE(card.summary.find("多云"), std::string::npos) << card.summary;
    EXPECT_NE(card.summary.find("20%"), std::string::npos) << card.summary;

    JsonValue payload;
    std::string perr;
    ASSERT_TRUE(parseJson(card.payloadJson, payload, perr)) << perr;
    const JsonValue* tempVal = payload.find("temperature");
    ASSERT_NE(tempVal, nullptr);
    ASSERT_TRUE(tempVal->isNumber());
    EXPECT_NEAR(tempVal->n, 12.0, 1e-9);
    const JsonValue* textVal = payload.find("weatherText");
    ASSERT_NE(textVal, nullptr);
    ASSERT_TRUE(textVal->isString());
    EXPECT_EQ(textVal->s, "多云");
    const JsonValue* cityVal = payload.find("city");
    ASSERT_NE(cityVal, nullptr);
    ASSERT_TRUE(cityVal->isString());
    EXPECT_EQ(cityVal->s, "北京");

    EXPECT_EQ(fetcher.monotonicAgeSec(), 0);

    // 30 秒后第一次失败：保留旧缓存，老化 30 秒。
    now += std::chrono::seconds(30);
    FeedCardEnvelope failedCard;
    EXPECT_FALSE(fetcher.fetchOnce(39.9042, 116.4074, "北京", failedCard, err));
    EXPECT_EQ(err, "simulated_network_failure");
    EXPECT_EQ(fetcher.monotonicAgeSec(), 30);
    FeedCardEnvelope cached;
    ASSERT_TRUE(fetcher.getCachedCard(cached));
    EXPECT_EQ(cached.docRev, 1u);
    EXPECT_EQ(cached.title, card.title);
    EXPECT_EQ(cached.summary, card.summary);

    // 再过 65 秒（累计 95 秒）第二次失败：旧缓存仍在，老化单调递增到 95 秒。
    now += std::chrono::seconds(65);
    EXPECT_FALSE(fetcher.fetchOnce(39.9042, 116.4074, "北京", failedCard, err));
    EXPECT_EQ(fetcher.monotonicAgeSec(), 95);
    ASSERT_TRUE(fetcher.getCachedCard(cached));
    EXPECT_EQ(cached.docRev, 1u);
    EXPECT_EQ(cached.summary, card.summary);

    // 第三次成功：docRev 递增到 2，老化归零。
    now += std::chrono::seconds(5);
    FeedCardEnvelope fresh;
    ASSERT_TRUE(fetcher.fetchOnce(39.9042, 116.4074, "北京", fresh, err)) << err;
    EXPECT_EQ(fresh.docRev, 2u);
    EXPECT_NE(fresh.summary.find("15.5°C"), std::string::npos) << fresh.summary;
    EXPECT_EQ(fetcher.monotonicAgeSec(), 0);
}

// 法定节假日、调休补班日、倒计时天数；未配置年份 tableExpired=true 且不猜测调休。
TEST(AssistantFeeds, HolidayTableEvaluatesAdjustedWorkdayAndFlagsExpiredYear) {
    const std::string fixture = R"({
  "version": 1,
  "years": {
    "2026": {
      "holidays": [
        {"name": "元旦", "start": "2026-01-01", "end": "2026-01-03"},
        {"name": "春节", "start": "2026-02-15", "end": "2026-02-23"},
        {"name": "国庆节", "start": "2026-10-01", "end": "2026-10-07"}
      ],
      "adjusted_workdays": [
        {"date": "2026-01-04", "name": "元旦调休补班"},
        {"date": "2026-02-28", "name": "春节调休补班"},
        {"date": "2026-10-10", "name": "国庆节调休补班"}
      ]
    }
  }
})";
    const auto path = writeTempFixture(L"holidays_fixture.json", fixture);
    HolidayTableLoader loader;
    std::string err;
    ASSERT_TRUE(loader.loadFromFile(path, err)) << err;
    EXPECT_TRUE(loader.hasYear(2026));
    EXPECT_FALSE(loader.hasYear(2027));

    // 法定节假日 + 下一节假日倒计时：1 月 2 日 → 2 月 15 日 = 44 天。
    const auto jan2 = loader.evaluateDate(2026, 1, 2);
    EXPECT_EQ(jan2.dayTag, "holiday");
    EXPECT_EQ(jan2.dayName, "元旦");
    EXPECT_FALSE(jan2.tableExpired);
    EXPECT_EQ(jan2.nextHolidayName, "春节");
    EXPECT_EQ(jan2.daysUntilNext, 44);

    // 调休补班日（周日 1 月 4 日）。
    const auto jan4 = loader.evaluateDate(2026, 1, 4);
    EXPECT_EQ(jan4.dayTag, "adjusted_workday");
    EXPECT_EQ(jan4.dayName, "元旦调休补班");
    EXPECT_FALSE(jan4.tableExpired);
    EXPECT_EQ(jan4.nextHolidayName, "春节");
    EXPECT_EQ(jan4.daysUntilNext, 42);

    // 普通工作日。
    const auto jan5 = loader.evaluateDate(2026, 1, 5);
    EXPECT_EQ(jan5.dayTag, "workday");
    EXPECT_TRUE(jan5.dayName.empty());
    EXPECT_EQ(jan5.nextHolidayName, "春节");
    EXPECT_EQ(jan5.daysUntilNext, 41);

    // 节前倒计时：9 月 29 日 → 10 月 1 日 = 2 天。
    const auto sep29 = loader.evaluateDate(2026, 9, 29);
    EXPECT_EQ(sep29.dayTag, "workday");
    EXPECT_EQ(sep29.nextHolidayName, "国庆节");
    EXPECT_EQ(sep29.daysUntilNext, 2);

    // 国庆假期内：当日为 holiday；表内已无后续节假日。
    const auto oct2 = loader.evaluateDate(2026, 10, 2);
    EXPECT_EQ(oct2.dayTag, "holiday");
    EXPECT_EQ(oct2.dayName, "国庆节");
    EXPECT_TRUE(oct2.nextHolidayName.empty());
    EXPECT_EQ(oct2.daysUntilNext, -1);

    // 国庆调休补班。
    const auto oct10 = loader.evaluateDate(2026, 10, 10);
    EXPECT_EQ(oct10.dayTag, "adjusted_workday");
    EXPECT_EQ(oct10.dayName, "国庆节调休补班");

    // 未配置年份：tableExpired=true，不盲猜调休与下一节假日。
    const auto y2027 = loader.evaluateDate(2027, 1, 1);
    EXPECT_TRUE(y2027.tableExpired);
    EXPECT_EQ(y2027.dayTag, "workday");
    EXPECT_TRUE(y2027.nextHolidayName.empty());
    EXPECT_EQ(y2027.daysUntilNext, -1);

#ifdef RK_TEST_SOURCE_ROOT
    HolidayTableLoader sample;
    const auto samplePath = std::filesystem::path(RK_TEST_SOURCE_ROOT) / "config" / "holidays_sample.json";
    ASSERT_TRUE(sample.loadFromFile(samplePath, err)) << err << " path=" << samplePath.string();
    EXPECT_TRUE(sample.hasYear(2026));
    const auto sampleNational = sample.evaluateDate(2026, 10, 1);
    EXPECT_EQ(sampleNational.dayTag, "holiday");
    EXPECT_EQ(sampleNational.dayName, "国庆节");
    EXPECT_FALSE(sampleNational.tableExpired);
    const auto sample2027 = sample.evaluateDate(2027, 1, 1);
    EXPECT_TRUE(sample2027.tableExpired);
#endif
}

// R-14：并发 loadFromFile 与 evaluateDate/hasYear/coveredYears 无竞态崩溃，且已知日期结果稳定。
TEST(AssistantFeeds, HolidayTableLoaderConcurrentLoadAndEvaluate) {
    const std::string fixture2026 = R"({
  "version": 1,
  "years": {
    "2026": {
      "holidays": [
        {"name": "元旦", "start": "2026-01-01", "end": "2026-01-03"},
        {"name": "春节", "start": "2026-02-15", "end": "2026-02-23"}
      ],
      "adjusted_workdays": [
        {"date": "2026-01-04", "name": "元旦调休补班"}
      ]
    }
  }
})";
    const std::string fixtureWith2027 = R"({
  "version": 1,
  "years": {
    "2026": {
      "holidays": [
        {"name": "元旦", "start": "2026-01-01", "end": "2026-01-03"},
        {"name": "春节", "start": "2026-02-15", "end": "2026-02-23"}
      ],
      "adjusted_workdays": [
        {"date": "2026-01-04", "name": "元旦调休补班"}
      ]
    },
    "2027": {
      "holidays": [
        {"name": "元旦", "start": "2027-01-01", "end": "2027-01-03"}
      ],
      "adjusted_workdays": []
    }
  }
})";
    const auto pathA = writeTempFixture(L"holidays_concurrent_a.json", fixture2026);
    const auto pathB = writeTempFixture(L"holidays_concurrent_b.json", fixtureWith2027);
    HolidayTableLoader loader;
    std::string err;
    ASSERT_TRUE(loader.loadFromFile(pathA, err)) << err;

    std::atomic<bool> ok{true};
    std::vector<std::thread> threads;
    for (int i = 0; i < 4; ++i) {
        threads.emplace_back([&loader, &ok, &pathA, &pathB, i] {
            for (int n = 0; n < 50; ++n) {
                std::string localErr;
                const std::filesystem::path& p = ((n + i) % 2 == 0) ? pathA : pathB;
                if (!loader.loadFromFile(p, localErr)) ok.store(false);
            }
        });
    }
    for (int i = 0; i < 4; ++i) {
        threads.emplace_back([&loader, &ok] {
            for (int n = 0; n < 200; ++n) {
                const auto jan4 = loader.evaluateDate(2026, 1, 4);
                if (jan4.dayTag != "adjusted_workday" || jan4.dayName != "元旦调休补班") ok.store(false);
                const auto jan2 = loader.evaluateDate(2026, 1, 2);
                if (jan2.dayTag != "holiday" || jan2.dayName != "元旦") ok.store(false);
                if (!loader.hasYear(2026)) ok.store(false);
                if (loader.coveredYears().empty()) ok.store(false);
            }
        });
    }
    for (auto& th : threads) th.join();
    EXPECT_TRUE(ok.load());
    EXPECT_TRUE(loader.hasYear(2026));
}
