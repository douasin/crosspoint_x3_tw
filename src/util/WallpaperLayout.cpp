#include "WallpaperLayout.h"

#include <HalStorage.h>
#include <Logging.h>
#include <TrustedTime.h>

#include <algorithm>
#include <cstdio>

#include "CrossPointSettings.h"
#include "util/FixedSleepImage.h"
#include "util/WallpaperSlots.h"

namespace wallpaper_layout {

namespace {
// One line: "<changedAt> <agreedAt> <slotsFirst> <transparentTones>"; a file without the last field
// has white alone.
constexpr char FILE_PATH[] = "/.crosspoint/wallpaper_layout.txt";
constexpr size_t MAX_FILE_BYTES = 64;
constexpr char OFF_DIR[] = "/sleep_off";
constexpr int OFF_PLACE = -1;
constexpr size_t MAX_FILE_NAME_BYTES = 160;

// What the file holds, kept once it is known, so that asking costs no reading of the card.
State keptState;
bool stateKept = false;

void save(const State& state) {
  keptState = state;
  stateKept = true;
  char line[64];
  snprintf(line, sizeof(line), "%lld %lld %d %u\n", static_cast<long long>(state.changedAt),
           static_cast<long long>(state.agreedAt), state.slotsFirst ? 1 : 0, static_cast<unsigned>(state.transparentTones));
  if (!Storage.writeFile(FILE_PATH, String(line))) LOG_ERR("WPL", "Could not write %s", FILE_PATH);
}

// Adds an LP line to `text` for every image in the folder at `dirPath`.
void appendPlaceLines(std::string& text, const char* dirPath, const int place) {
  auto dir = Storage.open(dirPath);
  if (!dir || !dir.isDirectory()) return;
  char name[MAX_FILE_NAME_BYTES];
  for (auto file = dir.openNextFile(); file; file = dir.openNextFile()) {
    if (file.isDirectory()) continue;
    file.getName(name, sizeof(name));
    if (name[0] == '\0' || name[0] == '.') continue;
    text += "LP " + std::to_string(place) + " " + name + "\n";
  }
}

// Sets the time of the last change of `state` to now.
void stampChangedNow(State& state) {
  const int64_t now = trustedtime::trustedNow();
  // With no clock to trust the change is still told apart from what was agreed, as the moment after.
  state.changedAt = now != 0 ? now : std::max(state.changedAt, state.agreedAt) + 1;
}
}  // namespace

State load() {
  if (stateKept) return keptState;
  State state;
  std::string stored;
  long long changedAt = 0;
  long long agreedAt = 0;
  int slotsFirst = 0;
  unsigned transparentTones = state.transparentTones;
  if (Storage.exists(FILE_PATH) && Storage.readFileToString("WPL", FILE_PATH, MAX_FILE_BYTES, stored) &&
      sscanf(stored.c_str(), "%lld %lld %d %u", &changedAt, &agreedAt, &slotsFirst, &transparentTones) >= 3) {
    state.changedAt = changedAt;
    state.agreedAt = agreedAt;
    state.slotsFirst = slotsFirst != 0;
    state.transparentTones = static_cast<uint8_t>(transparentTones) & TONES_THAT_CAN_BE_TRANSPARENT;
    keptState = state;
    stateKept = true;
    return state;
  }
  state.changedAt = trustedtime::trustedNow();
  // Without a clock to trust the answer is not kept: the next asking may have one.
  if (state.changedAt != 0) {
    keptState = state;
    stateKept = true;
  }
  return state;
}

bool isTimeSlotsBeforeFixedImage() { return load().slotsFirst; }

void setTimeSlotsBeforeFixedImageAndMarkChangedNow(const bool slotsFirst) {
  State state = load();
  state.slotsFirst = slotsFirst;
  stampChangedNow(state);
  save(state);
}

bool isToneTransparent(const int tone) { return (load().transparentTones >> tone) & 1; }

void setToneTransparentAndMarkChangedNow(const int tone, const bool transparent) {
  State state = load();
  const uint8_t bit = static_cast<uint8_t>(1 << tone);
  state.transparentTones = transparent ? state.transparentTones | bit : state.transparentTones & static_cast<uint8_t>(~bit);
  stampChangedNow(state);
  save(state);
}

void storeOrderAndTransparentTonesAsAgreedAt(const bool slotsFirst, const uint8_t transparentTones, const int64_t changedAt) {
  State state;
  state.changedAt = changedAt;
  state.agreedAt = changedAt;
  state.slotsFirst = slotsFirst;
  state.transparentTones = transparentTones & TONES_THAT_CAN_BE_TRANSPARENT;
  save(state);
}

void markChangedNow() {
  State state = load();
  stampChangedNow(state);
  save(state);
}

void markChangedAndAgreedAt(const int64_t changedAt) {
  State state = load();
  state.changedAt = changedAt;
  state.agreedAt = changedAt;
  save(state);
}

std::string text(const int64_t changedAt) {
  const State state = load();
  std::string text = "LT " + std::to_string(static_cast<long long>(changedAt)) + "\n";
  text += "LM " + std::to_string(SETTINGS.sleepScreen) + "\n";
  text += state.slotsFirst ? "LO slots fixed\n" : "LO fixed slots\n";
  const std::string fixedPath = fixed_sleep_image::path();
  text += "LX " + (fixedPath.empty() ? std::string("-") : fixedPath.substr(fixedPath.find_last_of('/') + 1)) + "\n";
  for (const auto& slot : wallpaper_slots::load()) {
    text += "LS " + std::to_string(slot.days) + " " + std::to_string(slot.start) + " " + std::to_string(slot.end) + "\n";
  }
  text += "LA " + std::to_string(state.transparentTones) + "\n";
  for (int slot = 0; slot < wallpaper_slots::SLOT_COUNT; ++slot) {
    appendPlaceLines(text, wallpaper_slots::dirOf(slot).c_str(), slot + 1);
  }
  appendPlaceLines(text, OFF_DIR, OFF_PLACE);
  return text;
}

}  // namespace wallpaper_layout
