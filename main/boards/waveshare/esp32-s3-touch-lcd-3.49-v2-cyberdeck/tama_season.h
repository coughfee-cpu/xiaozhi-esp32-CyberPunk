#ifndef CYBERDECK_TAMA_SEASON_H
#define CYBERDECK_TAMA_SEASON_H

#include <cstddef>
#include <cstdint>

// Seasonal festival rooms (PR #37). Pure (no clock, ESP-IDF or LVGL): the
// caller passes the local date as yyyymmdd, 0 while the clock is unknown.
//   - fixed windows: New Year Jan 1-7, Halloween Oct 20-31, Christmas Dec 15-31
//   - moving festivals from per-year tables for 2026-2030: Lunar New Year
//     (5 days before to 14 days after, i.e. to the 15th day), Hari Raya
//     Aidilfitri (2 days before to 14 days after), Deepavali (3 days either
//     side). Lunar New Year outside the table: Jan 21 - Feb 15. Hari Raya and
//     Deepavali outside the table: none (they move too far to guess).
//   - two windows overlapping: the festival whose main day is nearer wins
//     (ties: the earlier entry in Festival order).
namespace tama::season {

enum class Festival : uint8_t {
    kNone = 0,
    kChristmas,
    kNewYear,
    kLunarNewYear,
    kHariRaya,
    kHalloween,
    kDeepavali,
};
constexpr int kFestivals = 6;  // kChristmas .. kDeepavali

// First and last year of the moving-festival tables.
constexpr int kTableFirstYear = 2026;
constexpr int kTableLastYear = 2030;

// yyyymmdd -> days since 1970-01-01 (proleptic Gregorian); false if invalid.
bool DayNumber(int32_t yyyymmdd, int32_t& days);
// The festival shown on this local date (kNone: none, or clock unknown).
Festival FestivalOn(int32_t yyyymmdd);
const char* FestivalName(Festival f);  // "Christmas", ... ; "none"
const char* FestivalId(Festival f);    // "christmas", ... ; "none" (get_status)
// "2026-12-25", or "unknown" for 0 / an invalid date (get_status, boot log).
void FormatDate(int32_t yyyymmdd, char* out, size_t size);

}  // namespace tama::season

#endif  // CYBERDECK_TAMA_SEASON_H
