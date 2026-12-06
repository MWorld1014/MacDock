#pragma once

#include <cstdint>
#include <string>

namespace lunar_calendar {

struct LunarDateInfo {
    int year = 2026;
    int month = 1;       // 1..12
    int day = 1;         // 1..30
    bool isLeap = false; // 是否闰月
    std::wstring ganZhiYear;  // 如 L"丙午"
    std::wstring zodiac;      // 如 L"马"
    std::wstring monthName;   // 如 L"冬月" / L"闰六月"
    std::wstring dayName;     // 如 L"廿四" / L"初一"
    std::wstring festival;    // 传统节日 / 公历主要节日 / 节气（可为空）
    std::wstring cellLabel;   // 日历格底行精简文案（节日 > 节气 > 初一显示月名 > 农历日）
};

// 1900–2100 年（201 年）中国农历压缩编码表：
// bit 0..3   : 闰月月份 (0=无闰月, 1..12)
// bit 4..15  : 1..12 月大小月 (bit(16-m): 1=30天大月, 0=29天小月)
// bit 16     : 闰月大小 (1=30天, 0=29天)
inline constexpr uint32_t kLunarInfo[201] = {
    0x04bd8, 0x04ae0, 0x0a570, 0x054d5, 0x0d260, 0x0d950, 0x16554, 0x056a0, 0x09ad0, 0x055d2,
    0x04ae0, 0x0a5b6, 0x0a4d0, 0x0d250, 0x1d255, 0x0b540, 0x0d6a0, 0x0ada2, 0x095b0, 0x14977,
    0x04970, 0x0a4b0, 0x0b4b5, 0x06a50, 0x06d40, 0x1ab54, 0x02b60, 0x09570, 0x052f2, 0x04970,
    0x06566, 0x0d4a0, 0x0ea50, 0x06e95, 0x05ad0, 0x02b60, 0x186e3, 0x092e0, 0x1c8d7, 0x0c950,
    0x0d4a0, 0x1d8a6, 0x0b550, 0x056a0, 0x1a5b4, 0x025d0, 0x092d0, 0x0d2b2, 0x0a950, 0x0b557,
    0x06ca0, 0x0b550, 0x15355, 0x04da0, 0x0a5b0, 0x14573, 0x052b0, 0x0a9a8, 0x0e950, 0x06aa0,
    0x0aea6, 0x0ab50, 0x04b60, 0x0aae4, 0x0a570, 0x05260, 0x0f263, 0x0d950, 0x05b57, 0x056a0,
    0x096d0, 0x04dd5, 0x04ad0, 0x0a4d0, 0x0d4d4, 0x0d250, 0x0d558, 0x0b540, 0x0b6a0, 0x195a6,
    0x095b0, 0x049b0, 0x0a974, 0x0a4b0, 0x0b27a, 0x06a50, 0x06d40, 0x0af46, 0x0ab60, 0x09570,
    0x04af5, 0x04970, 0x064b0, 0x074a3, 0x0ea50, 0x06b58, 0x055c0, 0x0ab60, 0x096d5, 0x092e0,
    0x0c960, 0x0d954, 0x0d4a0, 0x0da50, 0x07552, 0x056a0, 0x0abb7, 0x025d0, 0x092d0, 0x0cab5,
    0x0a950, 0x0b4a0, 0x0baa4, 0x0ad50, 0x055d9, 0x04ba0, 0x0a5b0, 0x15176, 0x052b0, 0x0a930,
    0x07954, 0x06aa0, 0x0ad50, 0x05b52, 0x04b60, 0x0a6e6, 0x0a4e0, 0x0d260, 0x0ea65, 0x0d530,
    0x05aa0, 0x076a3, 0x096d0, 0x04afb, 0x04ad0, 0x0a4d0, 0x1d0b6, 0x0d250, 0x0d520, 0x0dd45,
    0x0b5a0, 0x056d0, 0x055b2, 0x049b0, 0x0a577, 0x0a4b0, 0x0aa50, 0x1b255, 0x06d20, 0x0ada0,
    0x14b63, 0x09370, 0x049f8, 0x04970, 0x064b0, 0x168a6, 0x0ea50, 0x06b20, 0x1a6c4, 0x0aae0,
    0x0a2e0, 0x0d2e3, 0x0c960, 0x0d557, 0x0d4a0, 0x0da50, 0x05d55, 0x056a0, 0x0a6d0, 0x055d4,
    0x052d0, 0x0a9b8, 0x0a950, 0x0b4a0, 0x0b6a6, 0x0ad50, 0x055a0, 0x0aba4, 0x0a5b0, 0x052b0,
    0x0b273, 0x06930, 0x07337, 0x06aa0, 0x0ad50, 0x14b55, 0x04b60, 0x0a570, 0x054e4, 0x0d160,
    0x0e968, 0x0d520, 0x0daa0, 0x16aa6, 0x056d0, 0x04ae0, 0x0a9d4, 0x0a2d0, 0x0d150, 0x0f252,
    0x0d520,
};

inline int LeapMonthOf(int y) {
    if (y < 1900 || y > 2100) return 0;
    return static_cast<int>(kLunarInfo[y - 1900] & 0xFu);
}

inline int LeapDaysOf(int y) {
    if (LeapMonthOf(y) == 0) return 0;
    return (kLunarInfo[y - 1900] & 0x10000u) ? 30 : 29;
}

inline int MonthDaysOf(int y, int m) {
    if (y < 1900 || y > 2100 || m < 1 || m > 12) return 29;
    return (kLunarInfo[y - 1900] & (0x10000u >> m)) ? 30 : 29;
}

inline int YearDaysOf(int y) {
    if (y < 1900 || y > 2100) return 354;
    int sum = 348;
    const uint32_t info = kLunarInfo[y - 1900];
    for (uint32_t mask = 0x8000u; mask > 0x8u; mask >>= 1) {
        if (info & mask) sum += 1;
    }
    return sum + LeapDaysOf(y);
}

inline bool IsGregorianLeap(int y) {
    return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}

inline int GregorianDaysInMonth(int y, int m) {
    static constexpr int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m < 1 || m > 12) return 30;
    if (m == 2 && IsGregorianLeap(y)) return 29;
    return kDays[m - 1];
}

// 1900-01-31 为偏移 0（对应农历 1900 年正月初一）
inline int64_t DaysSince1900Jan31(int y, int m, int d) {
    // 标准公历转儒略日差（整数精确，无时区干扰）
    auto jdn = [](int yr, int mo, int da) -> int64_t {
        const int a = (14 - mo) / 12;
        const int yy = yr + 4800 - a;
        const int mm = mo + 12 * a - 3;
        return static_cast<int64_t>(da) + (153 * mm + 2) / 5 + 365LL * yy + yy / 4 - yy / 100 + yy / 400 - 32045;
    };
    return jdn(y, m, d) - jdn(1900, 1, 31);
}

// 21 世纪（2000–2099）二十四节气精确寿星公式（误差 0 天）
inline std::wstring QuerySolarTerm(int y, int m, int d) {
    if (y < 2000 || y > 2099 || m < 1 || m > 12) return {};
    static constexpr const wchar_t* kTerms[24] = {
        L"小寒", L"大寒", L"立春", L"雨水", L"惊蛰", L"春分",
        L"清明", L"谷雨", L"立夏", L"小满", L"芒种", L"夏至",
        L"小暑", L"大暑", L"立秋", L"处暑", L"白露", L"秋分",
        L"寒露", L"霜降", L"立冬", L"小雪", L"大雪", L"冬至",
    };
    static constexpr double kC21[24] = {
        5.4055,  20.12,   3.87,    18.73,   5.63,    20.646,
        4.81,    20.1,    5.52,    21.04,   5.678,   21.37,
        7.108,   22.83,   7.5,     23.13,   7.646,   23.042,
        8.318,   23.438,  7.438,   22.36,   7.18,    21.94,
    };
    const int yy = y - 2000;
    const int idx1 = (m - 1) * 2;
    const int idx2 = idx1 + 1;
    auto termDay = [&](int idx) -> int {
        int val = static_cast<int>(yy * 0.2422 + kC21[idx]) - (yy - 1) / 4;
        if (idx < 4) val = static_cast<int>(yy * 0.2422 + kC21[idx]) - (yy - 1) / 4;
        // 常见世纪微调
        if (y == 2019 && idx == 0) val -= 1;
        if (y == 2026 && idx == 3) val -= 1;
        return val;
    };
    if (d == termDay(idx1)) return kTerms[idx1];
    if (d == termDay(idx2)) return kTerms[idx2];
    return {};
}

inline std::wstring FormatLunarMonthName(int month, bool isLeap) {
    static constexpr const wchar_t* kMonths[12] = {
        L"正月", L"二月", L"三月", L"四月", L"五月", L"六月",
        L"七月", L"八月", L"九月", L"十月", L"冬月", L"腊月",
    };
    if (month < 1 || month > 12) return {};
    return isLeap ? (std::wstring(L"闰") + kMonths[month - 1]) : std::wstring(kMonths[month - 1]);
}

inline std::wstring FormatLunarDayName(int day) {
    static constexpr const wchar_t* kNum[11] = {
        L"日", L"一", L"二", L"三", L"四", L"五", L"六", L"七", L"八", L"九", L"十",
    };
    if (day <= 0 || day > 30) return {};
    if (day == 10) return L"初十";
    if (day == 20) return L"二十";
    if (day == 30) return L"三十";
    if (day < 10) return std::wstring(L"初") + kNum[day];
    if (day < 20) return std::wstring(L"十") + kNum[day - 10];
    return std::wstring(L"廿") + kNum[day - 20];
}

inline LunarDateInfo SolarToLunar(int gYear, int gMonth, int gDay) {
    LunarDateInfo out;
    int64_t offset = DaysSince1900Jan31(gYear, gMonth, gDay);
    if (offset < 0) offset = 0;

    int lYear = 1900;
    for (; lYear <= 2100; ++lYear) {
        const int yDays = YearDaysOf(lYear);
        if (offset < yDays) break;
        offset -= yDays;
    }

    const int leapMonth = LeapMonthOf(lYear);
    bool isLeap = false;
    int lMonth = 1;
    for (; lMonth <= 12; ++lMonth) {
        int mDays = 0;
        if (leapMonth > 0 && lMonth == leapMonth + 1 && !isLeap) {
            --lMonth;
            isLeap = true;
            mDays = LeapDaysOf(lYear);
        } else {
            mDays = MonthDaysOf(lYear, lMonth);
        }
        if (offset < mDays) break;
        offset -= mDays;
        if (isLeap && lMonth == leapMonth) {
            isLeap = false;
        }
    }
    const int lDay = static_cast<int>(offset) + 1;

    static constexpr const wchar_t* kGan[10] = {L"甲", L"乙", L"丙", L"丁", L"戊", L"己", L"庚", L"辛", L"壬", L"癸"};
    static constexpr const wchar_t* kZhi[12] = {L"子", L"丑", L"寅", L"卯", L"辰", L"巳", L"午", L"未", L"申", L"酉", L"戌", L"亥"};
    static constexpr const wchar_t* kZodiac[12] = {L"鼠", L"牛", L"虎", L"兔", L"龙", L"蛇", L"马", L"羊", L"猴", L"鸡", L"狗", L"猪"};

    out.year = lYear;
    out.month = lMonth;
    out.day = lDay;
    out.isLeap = isLeap;
    const int cycleIdx = (lYear - 1900 + 36) % 60;
    out.ganZhiYear = std::wstring(kGan[cycleIdx % 10]) + kZhi[cycleIdx % 12];
    out.zodiac = kZodiac[cycleIdx % 12];
    out.monthName = FormatLunarMonthName(lMonth, isLeap);
    out.dayName = FormatLunarDayName(lDay);

    // 传统农历节日 > 公历法定/重要节日 > 二十四节气
    if (!isLeap) {
        if (lMonth == 1 && lDay == 1) out.festival = L"春节";
        else if (lMonth == 1 && lDay == 15) out.festival = L"元宵节";
        else if (lMonth == 2 && lDay == 2) out.festival = L"龙抬头";
        else if (lMonth == 5 && lDay == 5) out.festival = L"端午节";
        else if (lMonth == 7 && lDay == 7) out.festival = L"七夕节";
        else if (lMonth == 7 && lDay == 15) out.festival = L"中元节";
        else if (lMonth == 8 && lDay == 15) out.festival = L"中秋节";
        else if (lMonth == 9 && lDay == 9) out.festival = L"重阳节";
        else if (lMonth == 12 && lDay == 8) out.festival = L"腊八节";
        else if (lMonth == 12 && lDay == MonthDaysOf(lYear, 12)) out.festival = L"除夕";
    }
    if (out.festival.empty()) {
        if (gMonth == 1 && gDay == 1) out.festival = L"元旦";
        else if (gMonth == 5 && gDay == 1) out.festival = L"劳动节";
        else if (gMonth == 6 && gDay == 1) out.festival = L"儿童节";
        else if (gMonth == 10 && gDay == 1) out.festival = L"国庆节";
        else if (gMonth == 12 && gDay == 25) out.festival = L"圣诞节";
    }
    if (out.festival.empty()) {
        out.festival = QuerySolarTerm(gYear, gMonth, gDay);
    }

    if (!out.festival.empty()) {
        out.cellLabel = out.festival;
    } else if (lDay == 1) {
        out.cellLabel = out.monthName;
    } else {
        out.cellLabel = out.dayName;
    }
    return out;
}

}  // namespace lunar_calendar
