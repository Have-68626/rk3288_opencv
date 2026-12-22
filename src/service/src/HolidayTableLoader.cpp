#include "vf_service/HolidayTableLoader.h"

#include "vf_service/JsonLite.h"

#include <cctype>
#include <fstream>
#include <sstream>

namespace vf_service {
namespace {

constexpr int kTableFormatVersion = 1;

bool isLeapYear(int y) { return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0); }

int daysInMonth(int y, int m) {
    static constexpr int kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m < 1 || m > 12) return 0;
    if (m == 2 && isLeapYear(y)) return 29;
    return kDays[m - 1];
}

bool isValidDate(int y, int m, int d) {
    if (y < 1970 || y > 9999) return false;
    if (m < 1 || m > 12) return false;
    return d >= 1 && d <= daysInMonth(y, m);
}

// 纯公历日期 → 自 1970-01-01 起的天数（Howard Hinnant days_from_civil），不依赖时区/墙钟。
std::int64_t daysFromCivil(int y, int m, int d) {
    y -= (m <= 2) ? 1 : 0;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153u * static_cast<unsigned>(m + (m > 2 ? -3 : 9)) + 2u) / 5u + static_cast<unsigned>(d) - 1u;
    const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

bool parseDateString(const std::string& s, int& y, int& m, int& d) {
    if (s.size() != 10 || s[4] != '-' || s[7] != '-') return false;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (i == 4 || i == 7) continue;
        if (!std::isdigit(static_cast<unsigned char>(s[i]))) return false;
    }
    y = std::stoi(s.substr(0, 4));
    m = std::stoi(s.substr(5, 2));
    d = std::stoi(s.substr(8, 2));
    return isValidDate(y, m, d);
}

std::string jsonString(const JsonValue& obj, const char* key) {
    const JsonValue* v = obj.find(key);
    return (v && v->isString()) ? v->s : std::string();
}

}  // namespace

bool HolidayTableLoader::loadFromFile(const std::filesystem::path& path, std::string& errOut) {
    errOut.clear();
    if (path.empty()) {
        errOut = "empty_path";
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        errOut = "open_failed";
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    JsonValue root;
    std::string parseErr;
    if (!parseJson(ss.str(), root, parseErr) || !root.isObject()) {
        errOut = "invalid_json";
        return false;
    }
    const JsonValue* version = root.find("version");
    if (!version || !version->isNumber() || static_cast<int>(version->n) != kTableFormatVersion) {
        errOut = "unsupported_version";
        return false;
    }
    const JsonValue* years = root.find("years");
    if (!years || !years->isObject()) {
        errOut = "missing_years";
        return false;
    }

    std::map<int, YearTable> parsed;
    for (const auto& yearEntry : years->o) {
        const std::string& yearKey = yearEntry.first;
        const JsonValue& tableJson = yearEntry.second;
        if (yearKey.size() != 4) {
            errOut = "invalid_year_key";
            return false;
        }
        for (char c : yearKey) {
            if (!std::isdigit(static_cast<unsigned char>(c))) {
                errOut = "invalid_year_key";
                return false;
            }
        }
        const int year = std::stoi(yearKey);
        if (!isValidDate(year, 1, 1) || !tableJson.isObject()) {
            errOut = "invalid_year_table";
            return false;
        }
        YearTable table;

        if (const JsonValue* holidays = tableJson.find("holidays")) {
            if (!holidays->isArray()) {
                errOut = "invalid_holidays";
                return false;
            }
            for (const auto& h : holidays->a) {
                if (!h.isObject()) {
                    errOut = "invalid_holiday_entry";
                    return false;
                }
                HolidayRange range;
                range.name = jsonString(h, "name");
                int sy = 0, sm = 0, sd = 0, ey = 0, em = 0, ed = 0;
                if (range.name.empty() || !parseDateString(jsonString(h, "start"), sy, sm, sd) ||
                    !parseDateString(jsonString(h, "end"), ey, em, ed)) {
                    errOut = "invalid_holiday_entry";
                    return false;
                }
                if (sy != year || ey != year) {
                    errOut = "holiday_year_mismatch";
                    return false;
                }
                if (daysFromCivil(sy, sm, sd) > daysFromCivil(ey, em, ed)) {
                    errOut = "holiday_range_reversed";
                    return false;
                }
                range.startMonth = sm;
                range.startDay = sd;
                range.endMonth = em;
                range.endDay = ed;
                table.holidays.push_back(std::move(range));
            }
        }

        if (const JsonValue* adjusted = tableJson.find("adjusted_workdays")) {
            if (!adjusted->isArray()) {
                errOut = "invalid_adjusted_workdays";
                return false;
            }
            for (const auto& a : adjusted->a) {
                if (!a.isObject()) {
                    errOut = "invalid_adjusted_entry";
                    return false;
                }
                int ay = 0, am = 0, ad = 0;
                if (!parseDateString(jsonString(a, "date"), ay, am, ad) || ay != year) {
                    errOut = "invalid_adjusted_entry";
                    return false;
                }
                std::string name = jsonString(a, "name");
                if (name.empty()) name = "调休补班";
                table.adjustedWorkdays[{am, ad}] = std::move(name);
            }
        }
        parsed[year] = std::move(table);
    }
    if (parsed.empty()) {
        errOut = "empty_table";
        return false;
    }
    // 解析在锁外完成（失败不触碰既有表），仅原子替换 years_ 时持锁。
    {
        std::lock_guard<std::mutex> lock(mu_);
        years_ = std::move(parsed);
    }
    return true;
}

HolidayEvaluation HolidayTableLoader::evaluateDate(int year, int month, int day) const {
    std::lock_guard<std::mutex> lock(mu_);
    HolidayEvaluation out;
    out.dayTag = "workday";
    if (!isValidDate(year, month, day)) {
        out.tableExpired = true;
        return out;
    }
    const auto yearIt = years_.find(year);
    if (yearIt == years_.end()) {
        out.tableExpired = true;
        return out;
    }
    out.tableExpired = false;
    const YearTable& table = yearIt->second;

    const auto adjustedIt = table.adjustedWorkdays.find({month, day});
    if (adjustedIt != table.adjustedWorkdays.end()) {
        out.dayTag = "adjusted_workday";
        out.dayName = adjustedIt->second;
    } else {
        for (const auto& h : table.holidays) {
            if (month >= h.startMonth && month <= h.endMonth) {
                const int startSerial = h.startMonth * 100 + h.startDay;
                const int endSerial = h.endMonth * 100 + h.endDay;
                const int cur = month * 100 + day;
                if (cur >= startSerial && cur <= endSerial) {
                    out.dayTag = "holiday";
                    out.dayName = h.name;
                    break;
                }
            }
        }
    }

    // 下一法定节假日：全表中年份 >= 当日年份、起始日 >= 当日的最近一个。
    const std::int64_t today = daysFromCivil(year, month, day);
    std::int64_t best = -1;
    std::string bestName;
    for (const auto& entry : years_) {
        const int y = entry.first;
        if (y < year) continue;
        for (const auto& h : entry.second.holidays) {
            const std::int64_t start = daysFromCivil(y, h.startMonth, h.startDay);
            if (start < today) continue;
            if (best < 0 || start < best) {
                best = start;
                bestName = h.name;
            }
        }
    }
    if (best >= 0) {
        out.nextHolidayName = bestName;
        out.daysUntilNext = static_cast<int>(best - today);
    }
    return out;
}

bool HolidayTableLoader::hasYear(int year) const {
    std::lock_guard<std::mutex> lock(mu_);
    return years_.find(year) != years_.end();
}

std::vector<int> HolidayTableLoader::coveredYears() const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<int> out;
    out.reserve(years_.size());
    for (const auto& kv : years_) out.push_back(kv.first);
    return out;
}

}  // namespace vf_service
