#pragma once

#include <cstdint>

#include "CrossPointSettings.h"

// The sleep-screen mode expressed as independent choices: what is shown, plus
// two switches that only some sources accept. Every combination maps to
// exactly one CrossPointSettings::SLEEP_SCREEN_MODE and back.
namespace wallpaper_options {

enum class Source : uint8_t { BuiltInDark, BuiltInLight, Image, BookCover, Blank, CurrentScreen, Count };

struct Choices {
  Source source = Source::BuiltInDark;
  // Asleep from a book shows that book's cover instead of the source.
  bool coverWhenReading = false;
  // Drawn over the screen that was showing instead of replacing it.
  bool overlay = false;
};

inline bool canShowCoverWhenReading(const Source source) { return source == Source::Image; }

inline bool canOverlay(const Source source) { return source == Source::Image || source == Source::BookCover; }

inline Choices choicesOf(const uint8_t mode) {
  switch (mode) {
    case CrossPointSettings::LIGHT:
      return {Source::BuiltInLight, false, false};
    case CrossPointSettings::CUSTOM:
      return {Source::Image, false, false};
    case CrossPointSettings::COVER:
      return {Source::BookCover, false, false};
    case CrossPointSettings::COVER_CUSTOM:
      return {Source::Image, true, false};
    case CrossPointSettings::BLANK:
      return {Source::Blank, false, false};
    case CrossPointSettings::QUICK_RESUME:
      return {Source::CurrentScreen, false, false};
    case CrossPointSettings::TRANSPARENT_CUSTOM:
      return {Source::Image, false, true};
    case CrossPointSettings::COVER_TRANSPARENT:
      return {Source::BookCover, false, true};
    case CrossPointSettings::COVER_CUSTOM_TRANSPARENT:
      return {Source::Image, true, true};
    default:
      return {Source::BuiltInDark, false, false};
  }
}

// Switches the source does not accept are ignored.
inline uint8_t modeOf(const Choices choices) {
  const bool overlay = choices.overlay && canOverlay(choices.source);
  const bool coverWhenReading = choices.coverWhenReading && canShowCoverWhenReading(choices.source);
  switch (choices.source) {
    case Source::BuiltInLight:
      return CrossPointSettings::LIGHT;
    case Source::Image:
      if (coverWhenReading) return overlay ? CrossPointSettings::COVER_CUSTOM_TRANSPARENT : CrossPointSettings::COVER_CUSTOM;
      return overlay ? CrossPointSettings::TRANSPARENT_CUSTOM : CrossPointSettings::CUSTOM;
    case Source::BookCover:
      return overlay ? CrossPointSettings::COVER_TRANSPARENT : CrossPointSettings::COVER;
    case Source::Blank:
      return CrossPointSettings::BLANK;
    case Source::CurrentScreen:
      return CrossPointSettings::QUICK_RESUME;
    default:
      return CrossPointSettings::DARK;
  }
}

}  // namespace wallpaper_options
