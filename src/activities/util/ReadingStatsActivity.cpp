#include "ReadingStatsActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>
#include <TrustedTime.h>

#include <algorithm>
#include <cstdio>
#include <string>

#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "sync/LibrarySyncStore.h"

namespace {
constexpr int SIDE_MARGIN = 24;
constexpr int LINE_GAP = 10;
constexpr int SECTION_GAP = 28;

// The calendar: one column a week, the current week last; one row a day of the week, Monday first.
constexpr int WEEK_COUNT = 26;
constexpr int DAYS_PER_WEEK = 7;
constexpr int CELL_GAP = 3;
constexpr int MAX_CELL_SIZE = 18;
constexpr int DAY_LABEL_GAP = 8;
// A day with no reading is an empty square. With reading it is filled: lightly, then darker from
// each of these many minutes on.
constexpr uint32_t DARKER_FROM_MINUTES = 20;
constexpr uint32_t DARKEST_FROM_MINUTES = 60;
// The hours of the week: its rows stand a little further apart than its columns, so that every row
// has room for its label; the hour is written under every so many columns.
constexpr int HOURS_ROW_EXTRA_GAP = 6;
constexpr int HOUR_LABEL_EVERY = 6;
// The books: the least room between a book's name and its time.
constexpr int BOOK_NAME_GAP = 16;

const StrId DAY_LABELS[DAYS_PER_WEEK] = {
    StrId::STR_WALLPAPER_DAY_SHORT_MON, StrId::STR_WALLPAPER_DAY_SHORT_TUE, StrId::STR_WALLPAPER_DAY_SHORT_WED,
    StrId::STR_WALLPAPER_DAY_SHORT_THU, StrId::STR_WALLPAPER_DAY_SHORT_FRI, StrId::STR_WALLPAPER_DAY_SHORT_SAT,
    StrId::STR_WALLPAPER_DAY_SHORT_SUN};

std::string durationText(const uint32_t seconds) {
  const unsigned minutes = seconds / 60;
  char text[48];
  if (minutes >= 60) {
    snprintf(text, sizeof(text), tr(STR_READING_STATS_HOURS_MINUTES_FORMAT), minutes / 60, minutes % 60);
  } else {
    snprintf(text, sizeof(text), tr(STR_READING_STATS_MINUTES_FORMAT), minutes);
  }
  return text;
}

// A square of the calendar or of its key: empty for `level` 0, then light, darker, black.
void drawSquare(const GfxRenderer& renderer, const int x, const int y, const int size, const int level) {
  if (level == 0) {
    renderer.drawRect(x, y, size, size);
  } else if (level == 3) {
    renderer.fillRect(x, y, size, size);
  } else {
    renderer.fillRectDither(x, y, size, size, level == 1 ? Color::LightGray : Color::DarkGray);
    renderer.drawRect(x, y, size, size);
  }
}

int levelOfSeconds(const uint32_t seconds) {
  if (seconds == 0) return 0;
  if (seconds >= DARKEST_FROM_MINUTES * 60) return 3;
  return seconds >= DARKER_FROM_MINUTES * 60 ? 2 : 1;
}
}  // namespace

void ReadingStatsActivity::onEnter() {
  Activity::onEnter();
  const int64_t now = trustedtime::trustedNow();
  if (now == 0) {
    state_ = State::NoClock;
  } else {
    // Without a server nothing else writes the summary.
    if (LIBRARY_SYNC.url.empty()) reading_stats::mergeLogIntoSummaryAndRemoveLog(now);
    state_ = reading_stats::load(now, stats_) ? State::Shown : State::NoSummary;
  }
  requestUpdate();
}

void ReadingStatsActivity::loop() {
  using Button = MappedInputManager::Button;
  if (mappedInput.wasReleased(Button::Back)) {
    onGoHome();
    return;
  }
  if (state_ != State::Shown) return;
  const int step = mappedInput.wasReleased(Button::Right) ? 1 : mappedInput.wasReleased(Button::Left) ? VIEW_COUNT - 1 : 0;
  if (step == 0) return;
  view_ = static_cast<View>((static_cast<int>(view_) + step) % VIEW_COUNT);
  requestUpdate();
}

void ReadingStatsActivity::drawCalendar(const int top) const {
  const int pageWidth = renderer.getScreenWidth();
  int labelWidth = 0;
  for (const StrId label : DAY_LABELS) {
    labelWidth = std::max(labelWidth, renderer.getTextWidth(SMALL_FONT_ID, I18N.get(label)));
  }
  const int gridLeft = SIDE_MARGIN + labelWidth + DAY_LABEL_GAP;
  const int cellSize = std::min(MAX_CELL_SIZE, (pageWidth - SIDE_MARGIN - gridLeft + CELL_GAP) / WEEK_COUNT - CELL_GAP);
  const int step = cellSize + CELL_GAP;
  const int labelLift = (renderer.getLineHeight(SMALL_FONT_ID) - cellSize) / 2;
  for (int weekday = 0; weekday < DAYS_PER_WEEK; ++weekday) {
    // Every other row is labelled; the rows are closer together than a line of text is high.
    if (weekday % 2 == 0) {
      renderer.drawText(SMALL_FONT_ID, SIDE_MARGIN, top + weekday * step - labelLift, I18N.get(DAY_LABELS[weekday]));
    }
    for (int week = 0; week < WEEK_COUNT; ++week) {
      const int daysAgo = (WEEK_COUNT - 1 - week) * DAYS_PER_WEEK + stats_.weekdayToday - weekday;
      // The days of this week that are still to come have no square.
      if (daysAgo < 0 || daysAgo >= reading_stats::DAY_COUNT) continue;
      drawSquare(renderer, gridLeft + week * step, top + weekday * step, cellSize,
                 levelOfSeconds(stats_.secondsOfDay[static_cast<size_t>(daysAgo)]));
    }
  }
  drawShadeKey(gridLeft + WEEK_COUNT * step - CELL_GAP, top + DAYS_PER_WEEK * step + LINE_GAP, cellSize);
}

void ReadingStatsActivity::drawShadeKey(const int right, const int top, const int cellSize) const {
  const int step = cellSize + CELL_GAP;
  const int labelLift = (renderer.getLineHeight(SMALL_FONT_ID) - cellSize) / 2;
  const char* moreText = tr(STR_READING_STATS_MORE);
  int x = right - renderer.getTextWidth(SMALL_FONT_ID, moreText);
  renderer.drawText(SMALL_FONT_ID, x, top - labelLift, moreText);
  for (int level = 3; level >= 0; --level) {
    x -= step + (level == 3 ? CELL_GAP : 0);
    drawSquare(renderer, x, top, cellSize, level);
  }
  const char* lessText = tr(STR_READING_STATS_LESS);
  renderer.drawText(SMALL_FONT_ID, x - CELL_GAP * 2 - renderer.getTextWidth(SMALL_FONT_ID, lessText), top - labelLift,
                    lessText);
}

void ReadingStatsActivity::drawHours(const int top) const {
  const int pageWidth = renderer.getScreenWidth();
  int labelWidth = 0;
  for (const StrId label : DAY_LABELS) {
    labelWidth = std::max(labelWidth, renderer.getTextWidth(SMALL_FONT_ID, I18N.get(label)));
  }
  const int gridLeft = SIDE_MARGIN + labelWidth + DAY_LABEL_GAP;
  const int cellSize = std::min(
      MAX_CELL_SIZE, (pageWidth - SIDE_MARGIN - gridLeft + CELL_GAP) / reading_stats::HOURS_PER_DAY - CELL_GAP);
  const int step = cellSize + CELL_GAP;
  const int labelLift = (renderer.getLineHeight(SMALL_FONT_ID) - cellSize) / 2;
  // Shades are by share of the busiest hour: a third and two thirds of it are the steps.
  uint32_t busiest = 0;
  for (const auto& day : stats_.secondsOfWeekdayHour) busiest = std::max(busiest, *std::max_element(day.begin(), day.end()));
  for (int weekday = 0; weekday < DAYS_PER_WEEK; ++weekday) {
    renderer.drawText(SMALL_FONT_ID, SIDE_MARGIN, top + weekday * (step + HOURS_ROW_EXTRA_GAP) - labelLift,
                      I18N.get(DAY_LABELS[weekday]));
    for (int hour = 0; hour < reading_stats::HOURS_PER_DAY; ++hour) {
      const uint32_t seconds = stats_.secondsOfWeekdayHour[static_cast<size_t>(weekday)][static_cast<size_t>(hour)];
      const int level = seconds == 0 ? 0 : seconds * 3 > busiest * 2 ? 3 : seconds * 3 > busiest ? 2 : 1;
      drawSquare(renderer, gridLeft + hour * step, top + weekday * (step + HOURS_ROW_EXTRA_GAP), cellSize, level);
    }
  }
  // The hour under every sixth column.
  const int hoursTop = top + DAYS_PER_WEEK * (step + HOURS_ROW_EXTRA_GAP);
  for (int hour = 0; hour < reading_stats::HOURS_PER_DAY; hour += HOUR_LABEL_EVERY) {
    char text[4];
    snprintf(text, sizeof(text), "%d", hour);
    renderer.drawText(SMALL_FONT_ID, gridLeft + hour * step, hoursTop, text);
  }
  drawShadeKey(gridLeft + reading_stats::HOURS_PER_DAY * step - CELL_GAP,
               hoursTop + renderer.getLineHeight(SMALL_FONT_ID) + LINE_GAP, cellSize);
}

void ReadingStatsActivity::drawBooks(const int top, const int bottom) const {
  const int pageWidth = renderer.getScreenWidth();
  const int lineHeight = renderer.getLineHeight(UI_10_FONT_ID);
  int y = top;
  if (stats_.bookListFailed) {
    renderer.drawText(UI_10_FONT_ID, SIDE_MARGIN, y, tr(STR_READING_STATS_BOOKS_FAILED));
    return;
  }
  for (int i = 0; i < stats_.topBookCount; ++i) {
    const auto& book = stats_.topBooks[static_cast<size_t>(i)];
    if (y + lineHeight > bottom) break;
    const std::string duration = durationText(book.seconds);
    const int durationWidth = renderer.getTextWidth(UI_10_FONT_ID, duration.c_str());
    // A book goes by its folder's own name.
    const size_t slash = book.folder.find_last_of('/');
    const std::string name = book.folder == reading_stats::UNNAMED_BOOK
                                 ? std::string(tr(STR_READING_STATS_OTHER_BOOKS))
                                 : book.folder.substr(slash == std::string::npos ? 0 : slash + 1);
    const std::string shown = renderer.truncatedText(UI_10_FONT_ID, name.c_str(),
                                                     pageWidth - 2 * SIDE_MARGIN - durationWidth - BOOK_NAME_GAP);
    renderer.drawText(UI_10_FONT_ID, SIDE_MARGIN, y, shown.c_str());
    renderer.drawText(UI_10_FONT_ID, pageWidth - SIDE_MARGIN - durationWidth, y, duration.c_str());
    y += lineHeight + LINE_GAP;
  }
}

void ReadingStatsActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int pageWidth = renderer.getScreenWidth();
  const int pageHeight = renderer.getScreenHeight();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, tr(STR_READING_STATS), nullptr);

  if (state_ != State::Shown) {
    renderer.drawCenteredText(UI_10_FONT_ID, pageHeight / 2,
                              state_ == State::NoClock ? tr(STR_READING_STATS_NO_CLOCK) : tr(STR_READING_STATS_NO_SUMMARY));
  } else {
    const int lineHeight = renderer.getLineHeight(UI_12_FONT_ID);
    const int valueX = pageWidth / 2;
    int y = metrics.topPadding + metrics.headerHeight + SECTION_GAP;
    const auto drawRow = [&](const char* label, const std::string& value) {
      renderer.drawText(UI_12_FONT_ID, SIDE_MARGIN, y, label);
      renderer.drawText(UI_12_FONT_ID, valueX, y, value.c_str(), true, EpdFontFamily::BOLD);
      y += lineHeight + LINE_GAP;
    };
    drawRow(tr(STR_READING_STATS_TODAY), durationText(stats_.secondsOfDay[0]));
    drawRow(tr(STR_READING_STATS_THIS_WEEK), durationText(reading_stats::secondsThisWeek(stats_)));
    drawRow(tr(STR_READING_STATS_THIS_MONTH), durationText(reading_stats::secondsThisMonth(stats_)));
    drawRow(tr(STR_READING_STATS_TOTAL), durationText(stats_.totalSeconds));
    char daysInARow[32];
    snprintf(daysInARow, sizeof(daysInARow), tr(STR_READING_STATS_DAYS_FORMAT), reading_stats::daysInARow(stats_));
    drawRow(tr(STR_READING_STATS_IN_A_ROW), daysInARow);

    y += SECTION_GAP - LINE_GAP;
    char viewTitle[64];
    if (view_ == View::Calendar) {
      snprintf(viewTitle, sizeof(viewTitle), tr(STR_READING_STATS_WEEKS_FORMAT), WEEK_COUNT);
    } else {
      snprintf(viewTitle, sizeof(viewTitle), "%s",
               view_ == View::Hours ? tr(STR_READING_STATS_BY_HOUR) : tr(STR_READING_STATS_BY_BOOK));
    }
    char viewPlace[16];
    snprintf(viewPlace, sizeof(viewPlace), "%d / %d", static_cast<int>(view_) + 1, VIEW_COUNT);
    renderer.drawText(UI_10_FONT_ID, SIDE_MARGIN, y, viewTitle, true, EpdFontFamily::BOLD);
    renderer.drawText(UI_10_FONT_ID, pageWidth - SIDE_MARGIN - renderer.getTextWidth(UI_10_FONT_ID, viewPlace), y, viewPlace);
    y += renderer.getLineHeight(UI_10_FONT_ID) + LINE_GAP;
    if (view_ == View::Calendar) {
      drawCalendar(y);
    } else if (view_ == View::Hours) {
      drawHours(y);
    } else {
      drawBooks(y, pageHeight - metrics.buttonHintsHeight - LINE_GAP);
    }
  }

  const bool viewsShown = state_ == State::Shown;
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", viewsShown ? tr(STR_DIR_LEFT) : "",
                                            viewsShown ? tr(STR_DIR_RIGHT) : "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer();
}
