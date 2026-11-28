// nn::time's calendar structures, which the SDK functions (hle_time.cpp) and time:u (svc_time.cpp) both fill
#pragma once

#include <cstdint>
#include <ctime>

namespace nx {

struct CalendarTime {
    int16_t year;
    int8_t month;  // 1-12
    int8_t day;
    int8_t hour;
    int8_t minute;
    int8_t second;
    uint8_t _pad_7;
};
static_assert(sizeof(CalendarTime) == 0x8);

inline CalendarTime calendar_time(const std::tm& tm) {
    return {
        .year = int16_t(tm.tm_year + 1900),
        .month = int8_t(tm.tm_mon + 1),
        .day = int8_t(tm.tm_mday),
        .hour = int8_t(tm.tm_hour),
        .minute = int8_t(tm.tm_min),
        .second = int8_t(tm.tm_sec),
    };
}

struct CalendarAdditionalInfo {
    int32_t day_of_week;  // 0-6
    int32_t day_of_year;  // 0-365
    char time_zone[8];
    int32_t is_dst;
    int32_t utc_offset;  // in seconds
};
static_assert(sizeof(CalendarAdditionalInfo) == 0x18);

}  // namespace nx
