#ifndef CYBERDECK_TAMA_VOICE_H
#define CYBERDECK_TAMA_VOICE_H

#include <string>

// Name matching for the self.tama.* voice tools: what the assistant says
// ("synth noodles", "the gold crown", "akiba", "Byte Neko", "3") -> table
// indices in tama_data.h. Pure C++ (no ESP-IDF / LVGL), host-tested by
// scripts/tests/test_cyberdeck_tama.py.
namespace tama_voice {

// Lowercase letters / digits only ("Synth-Noodles" -> "synthnoodles");
// non-ASCII bytes are kept.
std::string Key(const std::string& s);
// Index of `query` in `names` (exact key, then one key containing the other,
// at least 3 characters), or a 1-based number ("2" -> 1); -1 if none.
int MatchName(const std::string& query, const char* const* names, int count);

int MatchFood(const std::string& query);         // meal ids 0..kMeals-1 (MealInfo)
int MatchSnack(const std::string& query);        // snack ids 0..kAllSnacks-1 (SnackInfo)
int MatchBackground(const std::string& query);   // room ids 0..kRooms-1 (RoomName), festival rooms too
int MatchSupp(const std::string& query);         // kSuppTable
// PR #42 furniture by name, alias ("fireplace", "tv", "lamp") or 1-based
// number: piece 0..kFurniture-1, else -1.
int MatchFurniture(const std::string& query);
int MatchDestination(const std::string& query);  // kDestinationNames
int MatchNpc(const std::string& query);          // kNpcTable
// Eggs by number or any name word ("neon_bio" -> 0, "chrome_core" -> 1, "egg_7" / "omega" -> 6), else -1.
int MatchEgg(const std::string& query);   // 0..kEggTypes-1: "egg_3", "3", "third", "plasma"
int MatchCup(const std::string& query);   // 0..kCupsAll-1: "rookie", "mega masters", "tag", "tag masters", "2"

}  // namespace tama_voice

#endif  // CYBERDECK_TAMA_VOICE_H
