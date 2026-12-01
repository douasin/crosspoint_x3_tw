#pragma once

#include "activities/Activity.h"
#include "util/ReadingStats.h"

// Reading time at a glance: today, this week, this month, in all, the run of days in a row, and
// under them one of three views, changed with left and right:
//   - a calendar of the last weeks with a square a day, darker the longer that day's reading;
//   - the hours of the week, a square an hour of a day of the week, darker the more was read then;
//   - the books read, longest first.
class ReadingStatsActivity final : public Activity {
 public:
  ReadingStatsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("ReadingStats", renderer, mappedInput) {}

  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  enum class State { NoClock, NoSummary, Shown };
  enum class View { Calendar, Hours, Books };
  static constexpr int VIEW_COUNT = 3;

  void drawCalendar(int top) const;
  void drawHours(int top) const;
  void drawBooks(int top, int bottom) const;
  // The key to the squares' shades: "less", the four squares, "more", ending at `right`.
  void drawShadeKey(int right, int top, int cellSize) const;

  State state_ = State::NoClock;
  View view_ = View::Calendar;
  reading_stats::Stats stats_;
};
