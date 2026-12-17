#include "ReadingStats.h"

#include <algorithm>
#include <cstdlib>
#include <string>

#include <FixedRecordCardSorter.h>
#include <HalStorage.h>
#include <Logging.h>
#include <ZipFile.h>

#include <cstdio>
#include <memory>
#include <optional>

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

// Seconds added for a book. The book's folder is in the names file; two adds are for the same book
// when the hash and the length of their folders are the same.
struct BookAdd {
  uint64_t folderHash;
  uint32_t folderOffset;
  uint32_t seconds;
  // Counts the adds, from 0.
  uint32_t sequence;
  uint16_t folderLength;
  uint16_t unused;
};

// What was added for one book in all.
struct BookTotal {
  // The sequence of the first add for the book.
  uint32_t firstSequence;
  uint32_t seconds;
  uint32_t folderOffset;
  uint16_t folderLength;
  uint16_t unused;
};

bool isBookAddBefore(const void* a, const void* b) {
  const auto* first = static_cast<const BookAdd*>(a);
  const auto* second = static_cast<const BookAdd*>(b);
  if (first->folderHash != second->folderHash) return first->folderHash < second->folderHash;
  if (first->folderLength != second->folderLength) return first->folderLength < second->folderLength;
  return first->sequence < second->sequence;
}

bool isBookTotalBefore(const void* a, const void* b) {
  return static_cast<const BookTotal*>(a)->firstSequence < static_cast<const BookTotal*>(b)->firstSequence;
}

// Seconds per book, added up on the card: however many books and adds there are, the memory used
// is that of the card sorter. Use: add() every count of seconds, then one of the two visits, once.
class BookSecondsOnCard {
 public:
  BookSecondsOnCard() {
    removeFiles();
    adds.emplace(sizeof(BookAdd), isBookAddBefore, BOOK_ADD_RUNS_PATH);
    failed = !adds->isReady() || !Storage.openFileForWrite("RSTAT", BOOK_NAMES_PATH, namesFile);
  }
  ~BookSecondsOnCard() {
    adds.reset();
    if (namesFile) namesFile.close();
    removeFiles();
  }
  BookSecondsOnCard(const BookSecondsOnCard&) = delete;
  BookSecondsOnCard& operator=(const BookSecondsOnCard&) = delete;

  // A failure here shows as a failed visit.
  void add(const std::string& folder, const uint32_t seconds) {
    if (failed) return;
    BookAdd record{};
    record.folderHash = ZipFile::fnvHash64(folder.data(), folder.size());
    record.folderOffset = namesSize;
    record.seconds = seconds;
    record.sequence = addCount;
    record.folderLength = static_cast<uint16_t>(folder.size());
    if (folder.size() > UINT16_MAX || namesFile.write(folder.data(), folder.size()) != folder.size() ||
        !adds->addRecordAndWriteRunWhenFull(&record)) {
      failed = true;
      return;
    }
    namesSize += record.folderLength;
    addCount++;
  }

  // Calls visit(folder, seconds in all, sequence of the book's first add) for every book, in no
  // order that matters. False when the card failed; some books may have been visited by then.
  template <typename Visit>
  bool sortAddsAndVisitEachBook(Visit visit) {
    std::string folder;
    return sortAddsAndVisitEachTotal([&](const BookTotal& total) {
      if (!readFolderOf(total, folder)) return false;
      visit(folder, total.seconds, total.firstSequence);
      return true;
    });
  }

  // The same, the books in the order of their first adds.
  template <typename Visit>
  bool sortAddsAndVisitEachBookInOrderOfFirstAdd(Visit visit) {
    FixedRecordCardSorter totals(sizeof(BookTotal), isBookTotalBefore, BOOK_TOTAL_RUNS_PATH);
    if (!totals.isReady()) return false;
    if (!sortAddsAndVisitEachTotal(
            [&](const BookTotal& total) { return totals.addRecordAndWriteRunWhenFull(&total); })) {
      return false;
    }
    HalFile totalsFile;
    if (!Storage.openFileForWrite("RSTAT", BOOK_TOTALS_PATH, totalsFile) ||
        !totals.writeSortedRecordsAndRemoveRunFile(totalsFile)) {
      return false;
    }
    const uint32_t totalCount = totals.recordCount();
    BookTotal records[RECORDS_PER_READ];
    std::string folder;
    for (uint32_t first = 0; first < totalCount; first += RECORDS_PER_READ) {
      const uint32_t readCount = std::min(RECORDS_PER_READ, totalCount - first);
      const size_t byteCount = readCount * sizeof(BookTotal);
      if (!totalsFile.seek(first * sizeof(BookTotal)) || totalsFile.read(records, byteCount) != static_cast<int>(byteCount)) {
        return false;
      }
      for (uint32_t i = 0; i < readCount; ++i) {
        if (!readFolderOf(records[i], folder)) return false;
        visit(folder, records[i].seconds, records[i].firstSequence);
      }
    }
    return true;
  }

 private:
  static constexpr char BOOK_NAMES_PATH[] = "/.crosspoint/reading_stats_books.names";
  static constexpr char BOOK_ADDS_PATH[] = "/.crosspoint/reading_stats_books.adds";
  static constexpr char BOOK_ADD_RUNS_PATH[] = "/.crosspoint/reading_stats_books.adds.runs";
  static constexpr char BOOK_TOTALS_PATH[] = "/.crosspoint/reading_stats_books.totals";
  static constexpr char BOOK_TOTAL_RUNS_PATH[] = "/.crosspoint/reading_stats_books.totals.runs";
  static constexpr uint32_t RECORDS_PER_READ = 16;

  static void removeFiles() {
    for (const char* path : {BOOK_NAMES_PATH, BOOK_ADDS_PATH, BOOK_ADD_RUNS_PATH, BOOK_TOTALS_PATH, BOOK_TOTAL_RUNS_PATH}) {
      if (Storage.exists(path)) Storage.remove(path);
    }
  }

  bool readFolderOf(const BookTotal& total, std::string& folder) {
    folder.resize(total.folderLength);
    return namesFile.seek(total.folderOffset) &&
           namesFile.read(folder.data(), total.folderLength) == static_cast<int>(total.folderLength);
  }

  // Sorts the adds so that those of a book lie together and calls visitTotal(total), which says
  // whether to go on, for every book.
  template <typename VisitTotal>
  bool sortAddsAndVisitEachTotal(VisitTotal visitTotal) {
    HalFile addsFile;
    const bool sorted = !failed && Storage.openFileForWrite("RSTAT", BOOK_ADDS_PATH, addsFile) &&
                        adds->writeSortedRecordsAndRemoveRunFile(addsFile);
    adds.reset();
    if (!sorted) return false;
    BookAdd records[RECORDS_PER_READ];
    BookTotal total{};
    uint64_t folderHashOfTotal = 0;
    bool totalStarted = false;
    for (uint32_t first = 0; first < addCount; first += RECORDS_PER_READ) {
      const uint32_t readCount = std::min(RECORDS_PER_READ, addCount - first);
      const size_t byteCount = readCount * sizeof(BookAdd);
      if (!addsFile.seek(first * sizeof(BookAdd)) || addsFile.read(records, byteCount) != static_cast<int>(byteCount)) {
        return false;
      }
      for (uint32_t i = 0; i < readCount; ++i) {
        const BookAdd& add = records[i];
        if (totalStarted && add.folderHash == folderHashOfTotal && add.folderLength == total.folderLength) {
          total.seconds += add.seconds;
          continue;
        }
        if (totalStarted && !visitTotal(total)) return false;
        total = BookTotal{add.sequence, add.seconds, add.folderOffset, add.folderLength, 0};
        folderHashOfTotal = add.folderHash;
        totalStarted = true;
      }
    }
    return !totalStarted || visitTotal(total);
  }

  std::optional<FixedRecordCardSorter> adds;
  HalFile namesFile;
  uint32_t namesSize = 0;
  uint32_t addCount = 0;
  bool failed = false;
};

// Adds the stretches of the reading log to `stats`: every gap counts up to the pause the rule
// allows, at the moment of the page it began at. A book of the log goes to `books` by its folder,
// which is how the summary names the books it knows.
void addReadingLog(reading_stats::Stats& stats, const int64_t today, const Rule& rule, BookSecondsOnCard& books) {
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
    if (slash != std::string::npos) books.add(path.substr(0, slash), secondsOfStretch);
  }
}

// Fills `stats` from the summary on the card, for the moment `nowEpoch`. With `ruleGiven` the days
// are laid out by that rule and the summary's own is passed over, so a card without a summary still
// gives empty stats; without it they are laid out by the rule the summary's first line gives.
// `rule` and `today` get the rule used and the day `nowEpoch` belongs to under it; the seconds of
// each book the summary names go to `books`. False when there is no rule to go by.
bool readSummary(const int64_t nowEpoch, const Rule* ruleGiven, reading_stats::Stats& stats, Rule& rule,
                 int64_t& today, BookSecondsOnCard& books) {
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
      if (*at == ' ' && at[1] != '\0') books.add(at + 1, seconds);
    }
  }
  return ruleKnown;
}

// Writes `stats`, laid out for the day `today` under `rule`, and the seconds of each book in
// `books`, as the summary on the card. False when the card did not take it; the summary that was
// there is then still there.
bool writeSummary(const reading_stats::Stats& stats, const Rule& rule, const int64_t today, BookSecondsOnCard& books) {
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
  const bool booksVisited = books.sortAddsAndVisitEachBookInOrderOfFirstAdd(
      [&](const std::string& folder, const uint32_t seconds, uint32_t) {
        writeLine("K " + std::to_string(seconds) + " " + folder + "\n");
      });
  written = written && booksVisited;
  file.close();
  if (written && Storage.replaceFile(SUMMARY_BEING_WRITTEN_PATH, SUMMARY_PATH)) return true;
  Storage.remove(SUMMARY_BEING_WRITTEN_PATH);
  return false;
}

}  // namespace

bool reading_stats::load(const int64_t nowEpoch, Stats& stats) {
  Rule rule;
  int64_t today = 0;
  BookSecondsOnCard books;
  if (!readSummary(nowEpoch, nullptr, stats, rule, today, books)) return false;
  addReadingLog(stats, today, rule, books);
  // Of two books read equally long, the one added first stands first.
  uint32_t firstSequences[TOP_BOOK_COUNT];
  stats.bookListFailed = !books.sortAddsAndVisitEachBook(
      [&](const std::string& folder, const uint32_t seconds, const uint32_t firstSequence) {
        int place = stats.topBookCount;
        while (place > 0 && (seconds > stats.topBooks[place - 1].seconds ||
                             (seconds == stats.topBooks[place - 1].seconds && firstSequence < firstSequences[place - 1]))) {
          place--;
        }
        if (place == TOP_BOOK_COUNT) return;
        if (stats.topBookCount < TOP_BOOK_COUNT) stats.topBookCount++;
        for (int i = stats.topBookCount - 1; i > place; --i) {
          stats.topBooks[i] = std::move(stats.topBooks[i - 1]);
          firstSequences[i] = firstSequences[i - 1];
        }
        stats.topBooks[place] = BookSeconds{folder, seconds};
        firstSequences[place] = firstSequence;
      });
  if (stats.bookListFailed) stats.topBookCount = 0;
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
  BookSecondsOnCard books;
  readSummary(nowEpoch, &ruleGiven, *stats, rule, today, books);
  addReadingLog(*stats, today, rule, books);
  if (!writeSummary(*stats, rule, today, books)) {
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
