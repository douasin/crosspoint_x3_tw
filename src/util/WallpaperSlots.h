#pragma once

#include <array>
#include <cstdint>
#include <ctime>
#include <string>

// Time slots for sleep images: each slot names weekdays and a time span, and
// owns a folder of images shown while it applies. Slots are tried in order;
// the first that applies wins.
namespace wallpaper_slots {

constexpr int SLOT_COUNT = 6;
// Times are counted in steps of this many minutes from midnight.
constexpr int STEP_MINUTES = 30;
constexpr int STEPS_PER_DAY = 24 * 60 / STEP_MINUTES;
constexpr int DAYS_PER_WEEK = 7;

struct Slot {
  // Bit 0 = Monday ... bit 6 = Sunday: the days the slot starts on.
  uint8_t days = 0;
  // In steps from midnight. An end at or before the start runs into the next day.
  uint8_t start = 9 * 60 / STEP_MINUTES;
  uint8_t end = 18 * 60 / STEP_MINUTES;
};

using Slots = std::array<Slot, SLOT_COUNT>;

// A slot applies at some time only once it has a day and a span that is not empty.
inline bool isSet(const Slot& slot) { return slot.days != 0 && slot.start != slot.end; }

// Unreadable or missing storage gives slots that are all unset.
Slots load();
bool save(const Slots& slots);

// The folder holding the images of the slot at `index`.
std::string dirOf(int index);

// Index of the first slot that applies at `moment`, or -1.
int activeSlotAt(const Slots& slots, const struct tm& moment);

}  // namespace wallpaper_slots
