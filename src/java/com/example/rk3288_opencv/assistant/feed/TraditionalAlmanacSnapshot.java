package com.example.rk3288_opencv.assistant.feed;

import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/**
 * 传统电子黄历快照（A3-3）。字段与设计规格 §7.1 对齐；
 * {@link #calibrationRequired} 为 true 时表示无有效时钟锚点，其余字段为空且不得展示翻日结果。
 */
public final class TraditionalAlmanacSnapshot {
    public String solarDate = "";
    public String lunarDate = "";
    public String ganZhiYear = "";
    public String ganZhiMonth = "";
    public String ganZhiDay = "";
    public String ganZhiHour = "";
    public String zodiac = "";
    public String solarTerm = "";
    public List<String> recommends = new ArrayList<>();          // 宜
    public List<String> avoids = new ArrayList<>();              // 忌
    public List<String> twelveHourFortune = new ArrayList<>();   // 十二时辰吉凶（子时起 12 项）
    public String chongSha = "";
    public Map<String, String> auspiciousDirections = new LinkedHashMap<>();  // 喜神/福神/财神/贵神
    public String dutyStar = "";          // 建除十二值星
    public String twentyEightStar = "";   // 二十八星宿
    public String twentyEightStarLuck = "";
    public String fetalGod = "";          // 胎神方位
    public String pengZuTaboo = "";       // 彭祖百忌
    public boolean calibrationRequired = false;
}
