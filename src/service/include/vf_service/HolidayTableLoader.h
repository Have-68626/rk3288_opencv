#pragma once

// 年度节假日/调休静态表加载器（A2-2）。
// 表格式见 config/holidays_sample.json：years."<YYYY>".holidays[{name,start,end}] 与
// adjusted_workdays[{date,name}]。日期计算为纯公历运算，不读取系统墙钟或时区。
// 未配置年份返回 tableExpired=true，不盲猜调休。

#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace vf_service {

struct HolidayEvaluation {
    std::string dayTag;          // workday | holiday | adjusted_workday
    std::string dayName;         // 当日节假日/调休补班名称（普通工作日为空）
    std::string nextHolidayName; // 下一个 start >= 当日 的法定节假日名称（无则空）
    int daysUntilNext = -1;      // 距下一法定节假日天数（无则 -1）
    bool tableExpired = false;   // 当日年份未配置：停用调休推断
};

class HolidayTableLoader {
public:
    bool loadFromFile(const std::filesystem::path& path, std::string& errOut);
    HolidayEvaluation evaluateDate(int year, int month, int day) const;
    bool hasYear(int year) const;
    std::vector<int> coveredYears() const;

private:
    struct HolidayRange {
        std::string name;
        int startMonth = 0;
        int startDay = 0;
        int endMonth = 0;
        int endDay = 0;
    };
    struct YearTable {
        std::vector<HolidayRange> holidays;
        std::map<std::pair<int, int>, std::string> adjustedWorkdays;  // (month, day) -> name
    };
    std::map<int, YearTable> years_;
    // R-14：后台刷新线程 loadFromFile 与请求线程 evaluateDate 并发访问 years_，全部公开方法须持锁。
    mutable std::mutex mu_;
};

}  // namespace vf_service
