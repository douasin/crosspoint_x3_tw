#pragma once

#include <cstdint>
#include <string>

// The layout of the sleep images as one thing: which sleep screen is used, whether the image chosen
// for every sleep or the time slots are looked at first, that image, the slots, and where each image
// is kept. Its parts live where they always did (the settings, util/FixedSleepImage.h,
// util/WallpaperSlots.h, the folders of images); here is what is said about the whole: when it was
// last changed, and its form as text for exchanging it with another holder of the same layout.
//
// The text, one item a line:
//   LT <time of the last change, Unix seconds>
//   LM <sleep screen mode>
//   LO <source looked at first> <source looked at second>     "fixed" and "slots"
//   LX <file name of the image chosen for every sleep, or ->
//   LS <days> <start> <end>                                  one line per slot, in order
//   LA <tones>                                               the tones left clear when an image is drawn
//                                                            over the current screen: bit n is the tone of
//                                                            value n (1 dark gray, 2 light gray, 3 white)
//   LP <place> <file name>                                   an image not in general use: the number of
//                                                            its slot from 1, or -1 when out of use
namespace wallpaper_layout {

constexpr int TONE_DARK_GRAY = 1;
constexpr int TONE_LIGHT_GRAY = 2;
constexpr int TONE_WHITE = 3;
// Black is never left clear.
constexpr uint8_t TONES_THAT_CAN_BE_TRANSPARENT = (1 << TONE_DARK_GRAY) | (1 << TONE_LIGHT_GRAY) | (1 << TONE_WHITE);

struct State {
  // When the layout was last changed, and the time of the last change the other holder is known to
  // have as well. The layout was changed here since then when the two differ.
  int64_t changedAt = 0;
  int64_t agreedAt = 0;
  // The time slots are looked at before the image chosen for every sleep.
  bool slotsFirst = false;
  // The tones left clear when an image is drawn over the current screen; see LA above.
  uint8_t transparentTones = 1 << TONE_WHITE;
};

// What is kept on the card; read from it once and answered from memory after that. With nothing kept
// yet the layout counts as changed now, so that it is handed over once; with no clock to trust it
// counts as not changed.
State load();

bool isTimeSlotsBeforeFixedImage();
void setTimeSlotsBeforeFixedImageAndMarkChangedNow(bool slotsFirst);

bool isToneTransparent(int tone);
void setToneTransparentAndMarkChangedNow(int tone, bool transparent);

// Keeps the parts of the layout that are kept here, as the other holder has them: the layout then
// counts as last changed at `changedAt` and as not changed here since.
void storeOrderAndTransparentTonesAsAgreedAt(bool slotsFirst, uint8_t transparentTones, int64_t changedAt);

// Call after any part of the layout was changed on this device.
void markChangedNow();

// The other holder has the layout as it is here, with `changedAt` as the time of its last change.
void markChangedAndAgreedAt(int64_t changedAt);

// The layout as text, with `changedAt` as the time of its last change.
std::string text(int64_t changedAt);

}  // namespace wallpaper_layout
