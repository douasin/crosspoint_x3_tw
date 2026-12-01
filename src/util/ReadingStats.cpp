#include "ReadingStats.h"

#include <algorithm>
#include <cstdlib>
#include <string>

#include <HalStorage.h>
#include <Logging.h>

#include <cstdio>
#include <memory>

#include "sync/LineListFile.h"
#include "util/ReadingLog.h"
#include "util/Timezones.h"

namespace {

constexpr int64_t SECONDS_PER_DAY = 86400;

// The rule the device counts by when it writes the summary itself.
constexpr uint32_t PAUSE_COUNTED_SECONDS_OF_DEVICE = 180;
constexpr int DAY_START_HOUR_OF_DEVICE = 4;
constexpr int MINUTES_PER_QUARTER_HOUR = 15;

constexpr char SUMMARY_BEING_WRITTEN_PATH[] = "/.crosspoint/reading_time_summary.txt.tmp";

// The rule the summary's first line gives.
struct Rule {
  uint32_t pauseCountedSeconds = 0;
  int dayStartHour = 0;
  int minutesAheadOfUtc = 0;
};

// The device's own rule: its clock's time zone, without daylight saving.
Rule ruleOfDevice() {
  Rule rule;
  rule.pauseCountedSeconds = PAUSE_COUNTED_SECONDS_OF_DEVICE;
  rule.dayStartHour = DAY_START_HOUR_OF_DEVICE;
  rule.minutesAheadOfUtc = timezones::table()[timezones::activeIndex()].stdOffsetQ * MINUTES_PER_QUARTER_HOUR;
  return rule;
}

// Days since 1970-01-01 of a date in the Gregorian calendar.
int64_t daysFromCivil(int year, const int month, const int day) {
  year -= month <= 2;
  const int64_t era = (year >= 0 ? year : year - 399) / 400;
  const int yearOfEra = static_cast<int>(year - era * 400);
  const int dayOfYear = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
  const int dayOfEra = yearOfEra * 365 + yearOfEra / 4 - yearOfEra / 100 + dayOfYear;
  return era * 146097 + dayOfEra - 719468;
}

struct CivilDate {
  int year = 0;
  int month = 0;
  int day = 0;
};

// The date in the Gregorian calendar of a count of days since 1970-01-01.
CivilDate civilDateOf(const int64_t days) {
  const int64_t shifted = days + 719468;
  const int64_t era = (shifted >= 0 ? shifted : shifted - 146096) / 146097;
  const int dayOfEra = static_cast<int>(shifted - era * 146097);
  const int yearOfEra = (dayOfEra - dayOfEra / 1460 + dayOfEra / 36524 - dayOfEra / 146096) / 365;
  const int dayOfYear = dayOfEra - (365 * yearOfEra + yearOfEra / 4 - yearOfEra / 100);
  const int monthFromMarch = (5 * dayOfYear + 2) / 153;
  CivilDate date;
  date.day = dayOfYear - (153 * monthFromMarch + 2) / 5 + 1;
  date.month = monthFromMarch < 10 ? monthFromMarch + 3 : monthFromMarch - 9;
  date.year = static_cast<int>(yearOfEra + era * 400) + (date.month <= 2 ? 1 : 0);
  return date;
}

// Which day, as days since 1970-01-01, the moment `epoch` belongs to under `rule`: the summary's
// local date, with the hours before the day's start counted to the day before.
int64_t dayOf(const int64_t epoch, const Rule& rule) {
  const int64_t shifted = epoch + rule.minutesAheadOfUtc * 60LL - rule.dayStartHour * 3600LL;
  return (shifted >= 0 ? shifted : shifted - (SECONDS_PER_DAY - 1)) / SECONDS_PER_DAY;
}

void addSecondsOnDay(reading_stats::Stats& stats, const int64_t today, const int64_t day, const uint32_t seconds) {
  const int64_t daysAgo = today - day;
  if (daysAgo >= 0 && daysAgo < reading_stats::DAY_COUNT) stats.secondsOfDay[static_cast<size_t>(daysAgo)] += seconds;
}

void addSecondsInHour(reading_stats::Stats& stats, const int64_t epoch, const Rule& rule, const uint32_t seconds) {
  const int64_t local = epoch + rule.minutesAheadOfUtc * 60LL;
  if (local < 0) return;
  // 1970-01-01 was a Thursday.
  const int weekday = static_cast<int>((local / SECONDS_PER_DAY + 3) % reading_stats::DAYS_PER_WEEK);
  const int hour = static_cast<int>(local % SECONDS_PER_DAY / 3600);
  stats.secondsOfWeekdayHour[static_cast<size_t>(weekday)][static_cast<size_t>(hour)] += seconds;
}

void addSecondsOfBook(reading_stats::Stats& stats, const std::string& folder, const uint32_t seconds) {
  for (auto& book : stats.books) {
    if (book.folder == folder) {
      book.seconds += seconds;
      return;
    }
  }
  stats.books.push_back(reading_stats::BookSeconds{folder, seconds});
}

// Adds the stretches of the reading log to `stats`: every gap counts up to the pause the rule
// allows, at the moment of the page it began at. A book of the log goes by its folder, which is
// how the summary names the books it knows; one the summary does not have is new to the list.
void addReadingLog(reading_stats::Stats& stats, const int64_t today, const Rule& rule) {
  LineReader log;
  if (!log.open(reading_log::LOG_PATH)) return;
  std::string line;
  while (log.readNextLine(line)) {
    char* at = nullptr;
    int64_t pageEpoch = std::strtoll(line.c_str(), &at, 10);
    if (at == line.c_str() || *at != ' ') continue;
    at++;
    uint32_t secondsOfStretch = 0;
    while (*at >= '0' && *at <= '9') {
      const uint32_t gap = static_cast<uint32_t>(std::strtoul(at, &at, 10));
      const uint32_t seconds = std::min(gap, rule.pauseCountedSeconds);
      addSecondsOnDay(stats, today, dayOf(pageEpoch, rule), seconds);
      addSecondsInHour(stats, pageEpoch, rule, seconds);
      secondsOfStretch += seconds;
      pageEpoch += gap;
      if (*at != ',') break;
      at++;
    }
    stats.totalSeconds += secondsOfStretch;
    if (*at != ' ') continue;
    const std::string path = at + 1;
    const size_t slash = path.find_last_of('/');
    if (slash != std::string::npos) addSecondsOfBook(stats, path.substr(0, slash), secondsOfStretch);
  }
}

// Fills `stats` from the summary on the card, for the moment `nowEpoch`. With `ruleGiven` the days
// are laid out by that rule and the summary's own is passed over, so a card without a summary still
// gives empty stats; without it they are laid out by the rule the summary's first line gives.
// `rule` and `today` get the rule used and the day `nowEpoch` belongs to under it. False when
// there is no rule to go by.
bool readSummary(const int64_t nowEpoch, const Rule* ruleGiven, reading_stats::Stats& stats, Rule& rule,
                 int64_t& today) {
  using namespace reading_stats;
  stats = Stats{};
  bool ruleKnown = false;
  const auto layOutDaysBy = [&](const Rule& ruleToUse) {
    rule = ruleToUse;
    ruleKnown = true;
    today = dayOf(nowEpoch, rule);
    // 1970-01-01 was a Thursday.
    stats.weekdayToday = static_cast<int>(((today % 7) + 7 + 3) % 7);
    stats.dayOfMonthToday = civilDateOf(today).day;
  };
  if (ruleGiven) layOutDaysBy(*ruleGiven);
  LineReader summary;
  if (!summary.open(SUMMARY_PATH)) return ruleKnown;
  std::string line;
  while (summary.readNextLine(line)) {
    if (line.rfind("C ", 0) == 0) {
      if (ruleGiven) continue;
      char* at = nullptr;
      Rule ruleOfSummary;
      ruleOfSummary.pauseCountedSeconds = static_cast<uint32_t>(std::strtoul(line.c_str() + 2, &at, 10));
      ruleOfSummary.dayStartHour = static_cast<int>(std::strtol(at, &at, 10));
      ruleOfSummary.minutesAheadOfUtc = static_cast<int>(std::strtol(at, &at, 10));
      layOutDaysBy(ruleOfSummary);
    } else if (line.rfind("S ", 0) == 0) {
      stats.totalSeconds += static_cast<uint32_t>(std::strtoul(line.c_str() + 2, nullptr, 10));
    } else if (ruleKnown && line.rfind("D ", 0) == 0 && line.size() >= 14) {
      const int year = std::atoi(line.substr(2, 4).c_str());
      const int month = std::atoi(line.substr(7, 2).c_str());
      const int day = std::atoi(line.substr(10, 2).c_str());
      addSecondsOnDay(stats, today, daysFromCivil(year, month, day),
                      static_cast<uint32_t>(std::strtoul(line.c_str() + 13, nullptr, 10)));
    } else if (line.rfind("H ", 0) == 0) {
      char* at = nullptr;
      const long weekday = std::strtol(line.c_str() + 2, &at, 10);
      const long hour = std::strtol(at, &at, 10);
      if (weekday >= 0 && weekday < DAYS_PER_WEEK && hour >= 0 && hour < HOURS_PER_DAY) {
        stats.secondsOfWeekdayHour[static_cast<size_t>(weekday)][static_cast<size_t>(hour)] +=
            static_cast<uint32_t>(std::strtoul(at, nullptr, 10));
      }
    } else if (line.rfind("K ", 0) == 0) {
      char* at = nullptr;
      const uint32_t seconds = static_cast<uint32_t>(std::strtoul(line.c_str() + 2, &at, 10));
      if (*at == ' ' && at[1] != '\0') stats.books.push_back(BookSeconds{at + 1, seconds});
    }
  }
  return ruleKnown;
}

// Writes `stats`, laid out for the day `today` under `rule`, as the summary on the card. False
// when the card did not take it; the summary that was there is then still there.
bool writeSummary(const reading_stats::Stats& stats, const Rule& rule, const int64_t today) {
  using namespace reading_stats;
  HalFile file;
  if (!Storage.openFileForWrite("RSTAT", SUMMARY_BEING_WRITTEN_PATH, file)) return false;
  bool written = true;
  char line[48];
  const auto writeLine = [&](const std::string& text) {
    written = written && file.write(text.data(), text.size()) == text.size();
  };
  snprintf(line, sizeof(line), "C %lu %d %d\n", static_cast<unsigned long>(rule.pauseCountedSeconds), rule.dayStartHour,
           rule.minutesAheadOfUtc);
  writeLine(line);
  snprintf(line, sizeof(line), "S %lu\n", static_cast<unsigned long>(stats.totalSeconds));
  writeLine(line);
  for (int daysAgo = 0; daysAgo < DAY_COUNT; ++daysAgo) {
    if (stats.secondsOfDay[daysAgo] == 0) continue;
    const CivilDate date = civilDateOf(today - daysAgo);
    snprintf(line, sizeof(line), "D %04d-%02d-%02d %lu\n", date.year, date.month, date.day,
             static_cast<unsigned long>(stats.secondsOfDay[daysAgo]));
    writeLine(line);
  }
  for (int weekday = 0; weekday < DAYS_PER_WEEK; ++weekday) {
    for (int hour = 0; hour < HOURS_PER_DAY; ++hour) {
      if (stats.secondsOfWeekdayHour[weekday][hour] == 0) continue;
      snprintf(line, sizeof(line), "H %d %d %lu\n", weekday, hour,
               static_cast<unsigned long>(stats.secondsOfWeekdayHour[weekday][hour]));
      writeLine(line);
    }
  }
  for (const auto& book : stats.books) {
    writeLine("K " + std::to_string(book.seconds) + " " + book.folder + "\n");
  }
  file.close();
  if (written && Storage.replaceFile(SUMMARY_BEING_WRITTEN_PATH, SUMMARY_PATH)) return true;
  Storage.remove(SUMMARY_BEING_WRITTEN_PATH);
  return false;
}

}  // namespace

bool reading_stats::load(const int64_t nowEpoch, Stats& stats) {
  Rule rule;
  int64_t today = 0;
  if (!readSummary(nowEpoch, nullptr, stats, rule, today)) return false;
  addReadingLog(stats, today, rule);
  std::stable_sort(stats.books.begin(), stats.books.end(),
                   [](const BookSeconds& a, const BookSeconds& b) { return a.seconds > b.seconds; });
  return true;
}

bool reading_stats::isLogLargeEnoughToMerge() {
  LineReader log;
  return log.open(reading_log::LOG_PATH) && log.fileSize() >= LOG_SIZE_TO_MERGE_AT;
}

bool reading_stats::mergeLogIntoSummaryAndRemoveLog(const int64_t nowEpoch) {
  const auto stats = std::make_unique<Stats>();
  const Rule ruleGiven = ruleOfDevice();
  Rule rule;
  int64_t today = 0;
  readSummary(nowEpoch, &ruleGiven, *stats, rule, today);
  addReadingLog(*stats, today, rule);
  if (!writeSummary(*stats, rule, today)) {
    LOG_ERR("RSTAT", "Could not write the summary; the log is kept");
    return false;
  }
  if (Storage.exists(reading_log::LOG_PATH)) Storage.remove(reading_log::LOG_PATH);
  return true;
}

uint32_t reading_stats::secondsThisWeek(const Stats& stats) {
  uint32_t seconds = 0;
  for (int daysAgo = 0; daysAgo <= stats.weekdayToday; ++daysAgo) seconds += stats.secondsOfDay[daysAgo];
  return seconds;
}

uint32_t reading_stats::secondsThisMonth(const Stats& stats) {
  uint32_t seconds = 0;
  for (int daysAgo = 0; daysAgo < stats.dayOfMonthToday && daysAgo < DAY_COUNT; ++daysAgo) {
    seconds += stats.secondsOfDay[daysAgo];
  }
  return seconds;
}

int reading_stats::daysInARow(const Stats& stats) {
  int daysAgo = stats.secondsOfDay[0] > 0 ? 0 : 1;
  int run = 0;
  while (daysAgo < DAY_COUNT && stats.secondsOfDay[daysAgo] > 0) {
    run++;
    daysAgo++;
  }
  return run;
}
