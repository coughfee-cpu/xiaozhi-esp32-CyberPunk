#include "tama_season.h"

#include <cstdio>
#include <cstdlib>

namespace tama::season {

namespace {

// Main days (yyyymmdd) of the moving festivals, kTableFirstYear..kTableLastYear.
// Published calendars; the Islamic dates depend on the moon sighting and may
// move by a day, which the windows absorb.
constexpr int kYears = kTableLastYear - kTableFirstYear + 1;
constexpr int32_t kLunarNewYear[kYears] = {20260217, 20270206, 20280126, 20290213, 20300203};
constexpr int32_t kHariRaya[kYears] = {20260320, 20270310, 20280227, 20290214, 20300204};
constexpr int32_t kDeepavali[kYears] = {20261108, 20271028, 20281017, 20291105, 20301026};

struct Window {
    Festival fest;
    int32_t first, last, main;  // day numbers
};

bool Valid(int y, int m, int d) {
    if (y < 1970 || y > 2199 || m < 1 || m > 12 || d < 1) {
        return false;
    }
    static constexpr int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    return d <= kDays[m - 1] + (m == 2 && leap ? 1 : 0);
}

// Days since 1970-01-01 (Howard Hinnant's days_from_civil).
int32_t FromCivil(int y, int m, int d) {
    y -= m <= 2 ? 1 : 0;
    const int era = y / 400;
    const int yoe = y - era * 400;
    const int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

int32_t Day(int y, int m, int d) { return FromCivil(y, m, d); }

// A table festival of year y: its window around the main day.
bool FromTable(const int32_t (&table)[kYears], int y, int before, int after, Festival f, Window& out) {
    if (y < kTableFirstYear || y > kTableLastYear) {
        return false;
    }
    int32_t main = 0;
    if (!DayNumber(table[y - kTableFirstYear], main)) {
        return false;
    }
    out = {f, main - before, main + after, main};
    return true;
}

}  // namespace

bool DayNumber(int32_t yyyymmdd, int32_t& days) {
    const int y = yyyymmdd / 10000, m = yyyymmdd / 100 % 100, d = yyyymmdd % 100;
    if (!Valid(y, m, d)) {
        return false;
    }
    days = Day(y, m, d);
    return true;
}

Festival FestivalOn(int32_t yyyymmdd) {
    int32_t today = 0;
    if (!DayNumber(yyyymmdd, today)) {
        return Festival::kNone;  // clock unknown
    }
    const int y = yyyymmdd / 10000;
    // Candidate windows touching this year (the Lunar New Year / Hari Raya of
    // `y` never reach back into December, so `y` alone is enough).
    Window w[6];
    int n = 0;
    w[n++] = {Festival::kChristmas, Day(y, 12, 15), Day(y, 12, 31), Day(y, 12, 25)};
    w[n++] = {Festival::kNewYear, Day(y, 1, 1), Day(y, 1, 7), Day(y, 1, 1)};
    if (Window t; FromTable(kLunarNewYear, y, 5, 14, Festival::kLunarNewYear, t)) {
        w[n++] = t;
    } else {
        w[n++] = {Festival::kLunarNewYear, Day(y, 1, 21), Day(y, 2, 15), Day(y, 2, 3)};
    }
    if (Window t; FromTable(kHariRaya, y, 2, 14, Festival::kHariRaya, t)) {
        w[n++] = t;
    }
    w[n++] = {Festival::kHalloween, Day(y, 10, 20), Day(y, 10, 31), Day(y, 10, 31)};
    if (Window t; FromTable(kDeepavali, y, 3, 3, Festival::kDeepavali, t)) {
        w[n++] = t;
    }
    Festival best = Festival::kNone;
    int32_t best_gap = 0;
    for (int i = 0; i < n; i++) {
        if (today < w[i].first || today > w[i].last) {
            continue;
        }
        const int32_t gap = std::abs(today - w[i].main);
        if (best == Festival::kNone || gap < best_gap ||
            (gap == best_gap && static_cast<uint8_t>(w[i].fest) < static_cast<uint8_t>(best))) {
            best = w[i].fest;
            best_gap = gap;
        }
    }
    return best;
}

const char* FestivalName(Festival f) {
    switch (f) {
        case Festival::kChristmas: return "Christmas";
        case Festival::kNewYear: return "New Year";
        case Festival::kLunarNewYear: return "Lunar New Year";
        case Festival::kHariRaya: return "Hari Raya";
        case Festival::kHalloween: return "Halloween";
        case Festival::kDeepavali: return "Deepavali";
        default: return "none";
    }
}

const char* FestivalId(Festival f) {
    switch (f) {
        case Festival::kChristmas: return "christmas";
        case Festival::kNewYear: return "new_year";
        case Festival::kLunarNewYear: return "lunar_new_year";
        case Festival::kHariRaya: return "hari_raya";
        case Festival::kHalloween: return "halloween";
        case Festival::kDeepavali: return "deepavali";
        default: return "none";
    }
}

void FormatDate(int32_t yyyymmdd, char* out, size_t size) {
    if (out == nullptr || size == 0) return;
    int32_t days = 0;
    if (!DayNumber(yyyymmdd, days)) {
        snprintf(out, size, "%s", "unknown");
        return;
    }
    snprintf(out, size, "%04d-%02d-%02d", static_cast<int>(yyyymmdd / 10000), static_cast<int>(yyyymmdd / 100 % 100),
             static_cast<int>(yyyymmdd % 100));
}

}  // namespace tama::season
