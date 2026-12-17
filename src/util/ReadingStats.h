#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

// Reading time, a day at a time, put together from two things on the card:
//   - the summary a server worked out (SUMMARY_PATH), which also carries the rule it used: how long a
//     pause between two pages still counts, at which hour a day begins, and its offset from UTC;
//   - the reading log (util/ReadingLog.h), which holds what the server has not been given yet. Its
//     stretches are counted here by the same rule, taken from the summary, and added on.
// Without a summary there is no rule, and nothing is counted.
//
// A device that hands its log to no server writes the summary itself, by a rule of its own: see
// mergeLogIntoSummaryAndRemoveLog.
//
// The summary is a text, a line a record:
//   C <pause that still counts, seconds> <hour a day begins> <minutes ahead of UTC>
//   S <seconds in all>
//   D <YYYY-MM-DD> <seconds that day>
//   H <day of the week, Monday 0> <hour> <seconds in that hour of that day of the week>
//   K <seconds> <folder of a book, or - for books it cannot name>
// Other lines are passed over.
namespace reading_stats {

constexpr char SUMMARY_PATH[] = "/.crosspoint/reading_time_summary.txt";

// Days kept, counting back from today.
constexpr int DAY_COUNT = 182;

constexpr int DAYS_PER_WEEK = 7;
constexpr int HOURS_PER_DAY = 24;
// The folder a book's line gives when the book cannot be named.
constexpr char UNNAMED_BOOK[] = "-";
// How many of the books read longest the stats hold, however many books were read.
constexpr int TOP_BOOK_COUNT = 16;

struct BookSeconds {
  // The book's folder, without a leading slash, or UNNAMED_BOOK.
  std::string folder;
  uint32_t seconds = 0;
};

struct Stats {
  // Seconds read on each day; [0] is today, [1] yesterday.
  std::array<uint32_t, DAY_COUNT> secondsOfDay{};
  // Seconds read in each hour of each day of the week, Monday first, by the clock (not by the hour
  // a day begins at).
  std::array<std::array<uint32_t, HOURS_PER_DAY>, DAYS_PER_WEEK> secondsOfWeekdayHour{};
  // The topBookCount books read longest, longest first. None when bookListFailed.
  std::array<BookSeconds, TOP_BOOK_COUNT> topBooks;
  int topBookCount = 0;
  // Set when the books could not be put together on the card.
  bool bookListFailed = false;
  uint32_t totalSeconds = 0;
  // Today's day of the week, Monday being 0, and its day of the month, by the summary's clock.
  int weekdayToday = 0;
  int dayOfMonthToday = 1;
};

// Fills `stats` for the moment `nowEpoch` (Unix time). False when there is no summary.
bool load(int64_t nowEpoch, Stats& stats);

// The size of the log from which it is merged into the summary to keep it from growing on.
constexpr size_t LOG_SIZE_TO_MERGE_AT = 64 * 1024;

// True when the log on the card has reached LOG_SIZE_TO_MERGE_AT.
bool isLogLargeEnoughToMerge();

// For a log that is handed to no server. Counts the log into the summary by the device's own rule
// (the pause that still counts, the hour a day begins, the clock's time zone), writes the summary
// laid out for the moment `nowEpoch`, and removes the log. A card without a summary gets one. Days
// further back than DAY_COUNT are kept in the total only. False when the card did not take the
// summary; the log is then left as it was.
bool mergeLogIntoSummaryAndRemoveLog(int64_t nowEpoch);

// Sums over `stats`: this week from Monday, this month from the 1st, and the run of days in a row
// with reading that reaches today (or yesterday, when today has none yet).
uint32_t secondsThisWeek(const Stats& stats);
uint32_t secondsThisMonth(const Stats& stats);
int daysInARow(const Stats& stats);

}  // namespace reading_stats
