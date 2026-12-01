#include "WallpaperSlots.h"

#include <HalStorage.h>
#include <Logging.h>

#include <cstdio>
#include <cstdlib>

namespace wallpaper_slots {

namespace {
// One line per slot: "<days> <start> <end>".
constexpr char FILE_PATH[] = "/.crosspoint/wallpaper_slots.txt";
constexpr size_t MAX_FILE_BYTES = 256;
constexpr int MINUTES_PER_DAY = 24 * 60;
constexpr int MINUTES_PER_WEEK = DAYS_PER_WEEK * MINUTES_PER_DAY;

// Monday = 0 ... Sunday = 6.
int dayIndexOf(const struct tm& moment) { return (moment.tm_wday + DAYS_PER_WEEK - 1) % DAYS_PER_WEEK; }

int minuteOfWeek(const struct tm& moment) {
  return dayIndexOf(moment) * MINUTES_PER_DAY + moment.tm_hour * 60 + moment.tm_min;
}

int lengthMinutes(const Slot& slot) {
  const int length = (static_cast<int>(slot.end) - static_cast<int>(slot.start)) * STEP_MINUTES;
  return length > 0 ? length : length + MINUTES_PER_DAY;
}
}  // namespace

Slots load() {
  Slots slots{};
  std::string text;
  if (!Storage.exists(FILE_PATH) || !Storage.readFileToString("WPS", FILE_PATH, MAX_FILE_BYTES, text)) return slots;
  const char* cursor = text.c_str();
  for (auto& slot : slots) {
    unsigned days = 0;
    unsigned start = 0;
    unsigned end = 0;
    int consumed = 0;
    if (sscanf(cursor, "%u %u %u%n", &days, &start, &end, &consumed) != 3) break;
    cursor += consumed;
    if (days >= (1U << DAYS_PER_WEEK) || start > STEPS_PER_DAY || end > STEPS_PER_DAY) continue;
    slot.days = static_cast<uint8_t>(days);
    slot.start = static_cast<uint8_t>(start);
    slot.end = static_cast<uint8_t>(end);
  }
  return slots;
}

bool save(const Slots& slots) {
  String text;
  for (const auto& slot : slots) {
    char line[24];
    snprintf(line, sizeof(line), "%u %u %u\n", static_cast<unsigned>(slot.days), static_cast<unsigned>(slot.start),
             static_cast<unsigned>(slot.end));
    text += line;
  }
  if (Storage.writeFile(FILE_PATH, text)) return true;
  LOG_ERR("WPS", "Could not write %s", FILE_PATH);
  return false;
}

std::string dirOf(const int index) { return "/sleep_slot_" + std::to_string(index + 1); }

int activeSlotAt(const Slots& slots, const struct tm& moment) {
  const int now = minuteOfWeek(moment);
  for (int index = 0; index < SLOT_COUNT; ++index) {
    const Slot& slot = slots[index];
    if (!isSet(slot)) continue;
    for (int day = 0; day < DAYS_PER_WEEK; ++day) {
      if (!(slot.days & (1U << day))) continue;
      const int startMinute = day * MINUTES_PER_DAY + slot.start * STEP_MINUTES;
      const int sinceStart = (now - startMinute + MINUTES_PER_WEEK) % MINUTES_PER_WEEK;
      if (sinceStart < lengthMinutes(slot)) return index;
    }
  }
  return -1;
}

}  // namespace wallpaper_slots
