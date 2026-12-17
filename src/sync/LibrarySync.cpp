#include "LibrarySync.h"

#include <DeviceSecret.h>
#include <Epub.h>
#include <HalClock.h>
#include <HalStorage.h>
#include <LibraryBuilder.h>
#include <Logging.h>
#include <SecureHttpClient.h>
#include <WiFi.h>
#include <wolfssl/wolfcrypt/hash.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <string_view>
#include <utility>

#include "LibrarySyncStore.h"
#include "LineListFile.h"
#include "activities/reader/ProgressFile.h"
#include "network/HttpDownloader.h"
#include "CrossPointSettings.h"
#include "util/BookCacheUtils.h"
#include "util/FixedSleepImage.h"
#include "util/Code39.h"
#include "util/PluginHttp.h"
#include "util/ReadingDisplay.h"
#include "util/ReadingLog.h"
#include "util/ReadingStats.h"
#include "util/WallpaperLayout.h"
#include "util/WallpaperSlots.h"

namespace library_sync {

namespace {
constexpr char CACHE_ROOT[] = "/.crosspoint";
// What was fetched, so the next sync knows what the device holds. One file per book, read only
// while that book is being worked on, plus one for the sleep images:
//   book_<id>.txt     F <content version> <spine> <page> <total> <path>   the position is the one last reported
//   wallpapers.txt    W <content version> <file name>
constexpr char FETCHED_DIR[] = "/.crosspoint/library_sync";
constexpr char FETCHED_WALLPAPERS_PATH[] = "/.crosspoint/library_sync/wallpapers.txt";
constexpr size_t MAX_FETCHED_LIST_BYTES = 32 * 1024;
constexpr char WANTED_LIST_PATH[] = "/.crosspoint/library_sync/wanted.txt";
// Lists of books that live only while a sync runs, on the card so that their size costs no memory:
// the ids of the books the server has, the ids of the books its list showed as changed, and the
// books to work on, one a line (see changedBookLineOf).
constexpr char BOOKS_ON_SERVER_PATH[] = "/.crosspoint/library_sync/books_on_server.tmp";
constexpr char CHANGED_BOOK_IDS_PATH[] = "/.crosspoint/library_sync/changed_book_ids.tmp";
constexpr char CHANGED_BOOKS_PATH[] = "/.crosspoint/library_sync/changed_books.tmp";
// The font supplement files fetched from the server. First line "V <server's version> <families
// asked about, comma separated>", then one "Y <content version> <family>/<file name>" a file.
constexpr char FETCHED_FONT_SUPPLEMENTS_PATH[] = "/.crosspoint/library_sync/font_supplements.txt";
// The same record as it is written anew during a sync; it takes the other's place when the sync got through.
constexpr char NEW_FONT_SUPPLEMENTS_PATH[] = "/.crosspoint/library_sync/font_supplements.txt.new";
// Where reading font families live on the card, one folder a family.
constexpr const char* FONT_DIRS[] = {"/.fonts", "/fonts"};
constexpr char JOURNAL_SUFFIX[] = ".done";
constexpr char REWRITTEN_SUFFIX[] = ".new";
// How many of a book's files the server is asked for at a time.
constexpr int BOOK_FILES_PER_PAGE = 20;
// Positions are reported once this much text of them has gathered.
constexpr size_t POSITION_BATCH_BYTES = 2048;
constexpr char PART_SUFFIX[] = ".part";
// A file is fetched in ranged requests of this size, see Session::Impl::fetchToFile.
constexpr uint32_t FILE_PIECE_BYTES = 8 * 1024;
constexpr int MAX_PIECE_FAILURES = 3;
// How many times in a row a fetched file may turn out not to hash to its content version.
constexpr int MAX_CONTENT_FAILURES = 3;
// How long a failed piece waits before it is asked for again, while the network is still joined.
constexpr unsigned long PIECE_RETRY_PAUSE_MS = 1000;
// How long to wait for the network to be joined again after it was lost.
constexpr unsigned long WIFI_REJOIN_WAIT_MS = 20000;
// How often a running file transfer asks whether to stop. Short enough that a brief key press is
// not missed between two askings; the asking itself must therefore be cheap.
constexpr unsigned long CANCEL_CHECK_INTERVAL_MS = 100;
constexpr char DEVICE_CODE_PURPOSE[] = "library_sync";
constexpr size_t DEVICE_CODE_CHARS = 16;
constexpr size_t MAX_LIST_BYTES = 16 * 1024;
constexpr size_t MAX_STATUS_BYTES = 512;
constexpr int BOOKS_PER_PAGE = 20;
constexpr int NO_POSITION = -1;
// Fetched sleep images go here unless a copy of that name already sits in one of the folders below.
constexpr char WALLPAPER_DIR[] = "/sleep";
constexpr const char* WALLPAPER_FIXED_DIRS[] = {"/sleep", "/.sleep", "/sleep_off"};

// The lists of a book's files are never held in memory: a book can have any number of files, and a
// sync works next to a live connection that needs the memory. Both lists are text files on the card,
// read a line at a time (see LineListFile.h):
//   the record of what was fetched    book_<id>.txt, one F line a file
//   the server's list of the book     WANTED_LIST_PATH, its F and P lines as the server sent them
// While a book's files are fetched, what changes for a file is appended to a journal, book_<id>.done,
// in the form of a record line; the journal is folded into the record when the book is done, or at the
// start of the next sync when this one was cut short.

// A content version as the server states it. Longer ones are cut to what fits, the same on every side.
struct ContentVersion {
  char text[24] = {};

  ContentVersion() = default;
  explicit ContentVersion(const std::string_view from) {
    const size_t length = std::min(from.size(), sizeof(text) - 1);
    memcpy(text, from.data(), length);
  }
  bool operator==(const ContentVersion& other) const { return strcmp(text, other.text) == 0; }
};

// One line of the record of a book's fetched files. The position is the one last reported.
struct RecordedFile {
  std::string path;  // as the server names it, without a leading "/"
  ContentVersion version;
  int spine = NO_POSITION;
  int page = NO_POSITION;
  int total = NO_POSITION;
};

// A file of a book as the server lists it.
struct WantedBookFile {
  std::string path;
  ContentVersion version;
  uint32_t size = 0;
};

struct WallpaperFile {
  std::string name;
  std::string version;
};

struct WantedFile {
  std::string path;
  std::string version;
  uint32_t size = 0;
};

struct ServerPosition {
  std::string path;
  int spine = 0;
  int page = 0;
  int total = 0;
  // Offset of the page's first character within the spine item; meaningful when hasOffset.
  bool hasOffset = false;
  uint32_t offset = 0;
};

struct ChangedBook {
  uint32_t id = 0;
  uint32_t version = 0;
  std::string title;
  // As the book list states it; corrected once the book's own list is read.
  int fileCount = 0;
  // How the reader names the place in this book, as the book list states it; empty for no naming.
  // Known only for a book that came from the book list of this sync.
  std::string readingDisplay;
  bool readingDisplayKnown = false;
};

// The reading position of a book as its cache holds it, with the raw bytes so it can be put back unchanged.
struct LocalPosition {
  bool present = false;
  uint8_t raw[10] = {};
  size_t length = 0;
  int spine = 0;
  int page = 0;
  int total = 0;
  // Offset of the page's first character within the spine item; meaningful when hasOffset.
  bool hasOffset = false;
  uint32_t offset = 0;
};

std::string sdPathOf(const std::string& serverPath) { return "/" + serverPath; }

// A whole line of the reading log: "<digits> <digits and commas> <path>".
bool isReadingLogLine(const std::string& line) {
  const size_t firstSpace = line.find(' ');
  if (firstSpace == std::string::npos || firstSpace == 0) return false;
  const size_t secondSpace = line.find(' ', firstSpace + 1);
  if (secondSpace == std::string::npos || secondSpace == firstSpace + 1 || secondSpace + 1 >= line.size()) return false;
  for (size_t i = 0; i < secondSpace; ++i) {
    const char c = line[i];
    const bool digit = c >= '0' && c <= '9';
    if (i < firstSpace ? !digit : i > firstSpace && !digit && c != ',') return false;
  }
  // A gap list neither begins nor ends with a comma.
  return line[firstSpace + 1] != ',' && line[secondSpace - 1] != ',';
}

std::string cachePathOf(const std::string& sdPath) { return Epub(sdPath, CACHE_ROOT).getCachePath(); }

LocalPosition readLocalPosition(const std::string& sdPath) {
  LocalPosition position;
  const std::string file = cachePathOf(sdPath) + "/progress.bin";
  if (!Storage.exists(file.c_str())) return position;
  HalFile handle;
  if (!Storage.openFileForRead("LSYNC", file, handle)) return position;
  const int read = handle.read(position.raw, sizeof(position.raw));
  // 4 bytes: spine and page. 6: plus the page total. 10: plus a text offset.
  if (read != 4 && read != 6 && read != 10) return position;
  position.length = static_cast<size_t>(read);
  position.spine = position.raw[0] | (position.raw[1] << 8);
  position.page = position.raw[2] | (position.raw[3] << 8);
  position.total = read >= 6 ? position.raw[4] | (position.raw[5] << 8) : 0;
  position.hasOffset = read == 10;
  if (position.hasOffset) {
    position.offset = static_cast<uint32_t>(position.raw[6]) | (static_cast<uint32_t>(position.raw[7]) << 8) |
                      (static_cast<uint32_t>(position.raw[8]) << 16) | (static_cast<uint32_t>(position.raw[9]) << 24);
  }
  position.present = true;
  return position;
}

bool writeLocalPosition(const std::string& sdPath, const uint8_t* raw, const size_t length) {
  // A sync seldom writes a reading position, and a wrong one costs the reader their place: each write
  // is logged with the position it replaces.
  {
    const LocalPosition before = readLocalPosition(sdPath);
    LOG_INF("LSYNC", "Position written for %s: spine %d page %d total %d (%u bytes); before: %s spine %d page %d total %d",
            sdPath.c_str() + sdPath.find_last_of('/') + 1, raw[0] | (raw[1] << 8), raw[2] | (raw[3] << 8),
            length >= 6 ? raw[4] | (raw[5] << 8) : 0, static_cast<unsigned>(length), before.present ? "present" : "absent",
            before.spine, before.page, before.total);
  }
  const std::string cachePath = cachePathOf(sdPath);
  Storage.mkdir(cachePath.c_str());
  return ProgressFile::writeAtomic(cachePath, raw, length);
}

// Writes a position the server holds as the book's reading position: with its text offset when it has one.
bool writeServerPositionAsLocal(const std::string& sdPath, const ServerPosition& position) {
  const uint8_t raw[10] = {static_cast<uint8_t>(position.spine & 0xFF),   static_cast<uint8_t>(position.spine >> 8),
                           static_cast<uint8_t>(position.page & 0xFF),    static_cast<uint8_t>(position.page >> 8),
                           static_cast<uint8_t>(position.total & 0xFF),   static_cast<uint8_t>(position.total >> 8),
                           static_cast<uint8_t>(position.offset & 0xFF),  static_cast<uint8_t>((position.offset >> 8) & 0xFF),
                           static_cast<uint8_t>((position.offset >> 16) & 0xFF), static_cast<uint8_t>(position.offset >> 24)};
  return writeLocalPosition(sdPath, raw, position.hasOffset ? 10 : 6);
}

// Every byte outside the unreserved set and "/" as %XX.
std::string encodedPath(const std::string& path) {
  static constexpr char HEX_DIGITS[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(path.size() * 3);
  for (const char c : path) {
    const auto byte = static_cast<unsigned char>(c);
    const bool plain = (byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') || (byte >= '0' && byte <= '9') ||
                       byte == '-' || byte == '_' || byte == '.' || byte == '~' || byte == '/';
    if (plain) {
      out += c;
    } else {
      out += '%';
      out += HEX_DIGITS[byte >> 4];
      out += HEX_DIGITS[byte & 0x0F];
    }
  }
  return out;
}

std::string deviceCode() {
  uint8_t secret[32];
  if (!deviceSecret(secret)) return {};
  uint8_t input[sizeof(secret) + sizeof(DEVICE_CODE_PURPOSE) - 1];
  memcpy(input, secret, sizeof(secret));
  memcpy(input + sizeof(secret), DEVICE_CODE_PURPOSE, sizeof(DEVICE_CODE_PURPOSE) - 1);
  uint8_t hash[32];
  if (wc_Sha256Hash(input, sizeof(input), hash) != 0) return {};
  char hex[65];
  for (size_t i = 0; i < sizeof(hash); i++) snprintf(hex + 2 * i, 3, "%02x", hash[i]);
  return std::string(hex, DEVICE_CODE_CHARS);
}

// Splits `line` into `count` space-separated fields; the last one takes the rest of the line.
bool splitFields(const std::string_view line, std::string_view* fields, const size_t count) {
  size_t start = 0;
  for (size_t i = 0; i + 1 < count; ++i) {
    const size_t space = line.find(' ', start);
    if (space == std::string_view::npos) return false;
    fields[i] = line.substr(start, space - start);
    start = space + 1;
  }
  fields[count - 1] = line.substr(start);
  return !fields[count - 1].empty();
}

int toInt(const std::string_view text) { return atoi(std::string(text).c_str()); }

uint32_t toUnsigned(const std::string_view text) {
  return static_cast<uint32_t>(strtoul(std::string(text).c_str(), nullptr, 10));
}

void forEachLine(const std::string_view text, const std::function<void(std::string_view)>& onLine) {
  size_t start = 0;
  while (start < text.size()) {
    size_t end = text.find('\n', start);
    if (end == std::string_view::npos) end = text.size();
    std::string_view line = text.substr(start, end - start);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (!line.empty()) onLine(line);
    start = end + 1;
  }
}

std::string fetchedListPathOf(const uint32_t bookId) {
  return std::string(FETCHED_DIR) + "/book_" + std::to_string(bookId) + ".txt";
}

std::string journalPathOf(const uint32_t bookId) { return fetchedListPathOf(bookId) + JOURNAL_SUFFIX; }

// "F <content version> <spine> <page> <total> <path>". False when the line is not one.
bool parseRecordLine(const std::string_view line, RecordedFile& file) {
  std::string_view fields[6];
  if (line.rfind("F ", 0) != 0 || !splitFields(line, fields, 6)) return false;
  file.version = ContentVersion(fields[1]);
  file.spine = toInt(fields[2]);
  file.page = toInt(fields[3]);
  file.total = toInt(fields[4]);
  file.path = std::string(fields[5]);
  return true;
}

std::string_view pathOfRecordLine(const std::string_view line) {
  std::string_view fields[6];
  return line.rfind("F ", 0) == 0 && splitFields(line, fields, 6) ? fields[5] : std::string_view();
}

std::string recordLineOf(const RecordedFile& file) {
  char start[80];
  snprintf(start, sizeof(start), "F %s %d %d %d ", file.version.text, file.spine, file.page, file.total);
  return start + file.path;
}

// "F <size> <content version> <path>" of the server's list. False when the line is not one.
bool parseWantedLine(const std::string_view line, WantedBookFile& file) {
  std::string_view fields[4];
  if (line.rfind("F ", 0) != 0 || !splitFields(line, fields, 4)) return false;
  file.size = toUnsigned(fields[1]);
  file.version = ContentVersion(fields[2]);
  file.path = std::string(fields[3]);
  return true;
}

std::string_view pathOfWantedLine(const std::string_view line) {
  std::string_view fields[4];
  return line.rfind("F ", 0) == 0 && splitFields(line, fields, 4) ? fields[3] : std::string_view();
}

// The path of a "P <spine> <page> <total> <offset or -> <path>" line.
std::string_view pathOfPositionLine(const std::string_view line) {
  std::string_view fields[6];
  return line.rfind("P ", 0) == 0 && splitFields(line, fields, 6) ? fields[5] : std::string_view();
}

bool writeLine(HalFile& file, const std::string& line) {
  return file.write(line.c_str(), line.size()) == line.size() && file.write("\n", 1) == 1;
}

// "<id> <version> <file count> <1 when the naming of the place is known, else 0> <the naming, or -
// for none> <title>". The title comes last because it may hold spaces, and may be empty.
std::string changedBookLineOf(const ChangedBook& book) {
  return std::to_string(book.id) + " " + std::to_string(book.version) + " " + std::to_string(book.fileCount) + " " +
         (book.readingDisplayKnown ? "1 " : "0 ") + (book.readingDisplay.empty() ? "-" : book.readingDisplay) + " " +
         book.title;
}

// False when the line is not one changedBookLineOf wrote.
bool parseChangedBookLine(const std::string_view line, ChangedBook& book) {
  std::string_view fields[5];
  size_t start = 0;
  for (auto& field : fields) {
    const size_t space = line.find(' ', start);
    if (space == std::string_view::npos) return false;
    field = line.substr(start, space - start);
    start = space + 1;
  }
  book.id = toUnsigned(fields[0]);
  book.version = toUnsigned(fields[1]);
  book.fileCount = toInt(fields[2]);
  book.readingDisplayKnown = fields[3] == "1";
  book.readingDisplay = fields[4] == "-" ? std::string() : std::string(fields[4]);
  book.title = std::string(line.substr(start));
  return true;
}

// The folder, as the server names it, of the first file in a book's record; empty when the book has
// no record yet.
std::string folderOfFirstRecordedFile(const uint32_t bookId) {
  LineReader record;
  if (!record.open(fetchedListPathOf(bookId))) return {};
  std::string line;
  while (record.readNextLine(line)) {
    const std::string_view path = pathOfRecordLine(line);
    if (path.empty()) continue;
    const size_t slash = path.find_last_of('/');
    return slash == std::string_view::npos ? std::string() : std::string(path.substr(0, slash));
  }
  return {};
}

// Folds the journal of a book into its record: a file the journal has takes the journal's line, and
// files only the journal has are added at the end. The journal is removed. Nothing happens, and
// nothing on the card is touched, without one. False when the card could not be written; the journal
// then stays for the next try.
bool foldJournalIntoRecord(const uint32_t bookId) {
  const std::string journalPath = journalPathOf(bookId);
  if (!Storage.exists(journalPath.c_str())) return true;
  const std::string recordPath = fetchedListPathOf(bookId);
  const std::string rewrittenPath = recordPath + REWRITTEN_SUFFIX;
  HalFile rewritten;
  if (!Storage.openFileForWrite("LSYNC", rewrittenPath, rewritten)) {
    LOG_ERR("LSYNC", "Could not write %s", rewrittenPath.c_str());
    return false;
  }
  bool written = true;
  std::string line;
  std::string journalLine;
  {
    LineReader record;
    PathLineFinder journal;
    journal.open(journalPath, pathOfRecordLine);
    record.open(recordPath);
    while (record.readNextLine(line)) {
      const std::string path(pathOfRecordLine(line));
      if (path.empty()) continue;
      written = writeLine(rewritten, journal.find(path, journalLine) ? journalLine : line) && written;
    }
  }
  {
    LineReader journal;
    PathLineFinder record;
    record.open(recordPath, pathOfRecordLine);
    journal.open(journalPath);
    while (journal.readNextLine(journalLine)) {
      const std::string path(pathOfRecordLine(journalLine));
      if (path.empty() || record.find(path, line)) continue;
      written = writeLine(rewritten, journalLine) && written;
    }
  }
  rewritten.close();
  if (!written || !Storage.replaceFile(rewrittenPath.c_str(), recordPath.c_str())) {
    LOG_ERR("LSYNC", "Could not write %s", recordPath.c_str());
    Storage.remove(rewrittenPath.c_str());
    return false;
  }
  Storage.remove(journalPath.c_str());
  return true;
}

std::vector<WallpaperFile> loadFetchedWallpapers() {
  std::vector<WallpaperFile> files;
  std::string text;
  if (!Storage.exists(FETCHED_WALLPAPERS_PATH) ||
      !Storage.readFileToString("LSYNC", FETCHED_WALLPAPERS_PATH, MAX_FETCHED_LIST_BYTES, text)) {
    return files;
  }
  forEachLine(text, [&files](const std::string_view line) {
    std::string_view fields[3];
    if (line.rfind("W ", 0) != 0 || !splitFields(line, fields, 3)) return;
    files.push_back(WallpaperFile{std::string(fields[2]), std::string(fields[1])});
  });
  return files;
}

bool saveFetchedWallpapers(const std::vector<WallpaperFile>& files) {
  String text;
  for (const auto& file : files) {
    text += "W ";
    text += file.version.c_str();
    text += ' ';
    text += file.name.c_str();
    text += '\n';
  }
  Storage.mkdir(FETCHED_DIR);
  if (Storage.writeFile(FETCHED_WALLPAPERS_PATH, text)) return true;
  LOG_ERR("LSYNC", "Could not write %s", FETCHED_WALLPAPERS_PATH);
  return false;
}

// "P <spine> <page> <total> <offset or -> <path>". Returns false when the line is not one.
bool parsePositionLine(const std::string_view line, ServerPosition& position) {
  std::string_view fields[6];
  if (line.rfind("P ", 0) != 0 || !splitFields(line, fields, 6)) return false;
  position.spine = toInt(fields[1]);
  position.page = toInt(fields[2]);
  position.total = toInt(fields[3]);
  position.hasOffset = fields[4] != "-";
  position.offset = position.hasOffset ? toUnsigned(fields[4]) : 0;
  position.path = std::string(fields[5]);
  return true;
}

// Takes over the position another device reported for this file, when there is one: writes it as the
// file's reading position and records it as the one last reported, so it is not reported back. A file
// whose position on the card moved since it was last reported keeps its own; that one is about to be
// reported instead. Returns true when a position was taken.
bool takePositionReportedElsewhereAndRecordIt(RecordedFile& file, const std::vector<ServerPosition>& elsewhere) {
  const auto position = std::find_if(elsewhere.begin(), elsewhere.end(),
                                     [&file](const ServerPosition& p) { return p.path == file.path; });
  if (position == elsewhere.end()) return false;
  const std::string sdPath = sdPathOf(file.path);
  if (!Storage.exists(sdPath.c_str())) return false;
  const LocalPosition local = readLocalPosition(sdPath);
  const bool movedHere = local.present && (file.spine != local.spine || file.page != local.page || file.total != local.total);
  if (movedHere) return false;
  LOG_INF("LSYNC", "Position: taking the one another device reported");
  if (!writeServerPositionAsLocal(sdPath, *position)) return false;
  file.spine = position->spine;
  file.page = position->page;
  file.total = position->total;
  return true;
}

// Where a sleep image of this name sits on the card, or empty when it is nowhere.
std::string findWallpaperOnCard(const std::string& name) {
  for (const char* dir : WALLPAPER_FIXED_DIRS) {
    const std::string candidate = std::string(dir) + "/" + name;
    if (Storage.exists(candidate.c_str())) return candidate;
  }
  for (int slot = 0; slot < wallpaper_slots::SLOT_COUNT; ++slot) {
    const std::string candidate = wallpaper_slots::dirOf(slot) + "/" + name;
    if (Storage.exists(candidate.c_str())) return candidate;
  }
  return {};
}

// Makes the layout of the sleep images here (util/WallpaperLayout.h) what `layoutText` says, which
// is the server's layout in the lines of that header: the sleep screen mode, the slots, which source
// is looked at first and the tones left clear are stored, every image of `imageNames` that is on the
// card is moved to the folder of the place it is given (one given none is in general use), and the
// image chosen for every sleep is set. The layout then counts as last changed at `changedAt` and as
// not changed here since.
void storeServerWallpaperLayoutAndMoveImagesToTheirPlaces(const std::string& layoutText,
                                                          const std::vector<std::string>& imageNames,
                                                          const int64_t changedAt) {
  constexpr int GENERAL_PLACE = 0;
  constexpr int OFF_PLACE = -1;
  int mode = SETTINGS.sleepScreen;
  bool slotsFirst = false;
  unsigned transparentTones = 1U << wallpaper_layout::TONE_WHITE;
  std::string fixedName;
  wallpaper_slots::Slots slots = wallpaper_slots::load();
  int slotsRead = 0;
  std::vector<std::pair<std::string, int>> places;
  forEachLine(layoutText, [&](const std::string_view lineView) {
    const std::string line(lineView);
    const char* rest = line.c_str() + 3;
    if (line.rfind("LM ", 0) == 0) {
      mode = std::atoi(rest);
    } else if (line.rfind("LO ", 0) == 0) {
      slotsFirst = line.rfind("LO slots", 0) == 0;
    } else if (line.rfind("LX ", 0) == 0) {
      if (std::string(rest) != "-") fixedName = rest;
    } else if (line.rfind("LA ", 0) == 0) {
      transparentTones = static_cast<unsigned>(std::atoi(rest));
    } else if (line.rfind("LS ", 0) == 0) {
      unsigned days = 0;
      unsigned start = 0;
      unsigned end = 0;
      if (slotsRead < wallpaper_slots::SLOT_COUNT && sscanf(rest, "%u %u %u", &days, &start, &end) == 3) {
        slots[slotsRead].days = static_cast<uint8_t>(days);
        slots[slotsRead].start = static_cast<uint8_t>(start);
        slots[slotsRead].end = static_cast<uint8_t>(end);
        slotsRead++;
      }
    } else if (line.rfind("LP ", 0) == 0) {
      const size_t nameAt = line.find(' ', 3);
      if (nameAt != std::string::npos) places.emplace_back(line.substr(nameAt + 1), std::atoi(rest));
    }
  });

  if (mode >= 0 && mode < CrossPointSettings::SLEEP_SCREEN_MODE_COUNT) {
    SETTINGS.sleepScreen = static_cast<uint8_t>(mode);
    SETTINGS.saveToFile();
  }
  wallpaper_slots::save(slots);

  for (const std::string& name : imageNames) {
    const std::string current = findWallpaperOnCard(name);
    if (current.empty()) continue;
    const auto given = std::find_if(places.begin(), places.end(),
                                    [&name](const std::pair<std::string, int>& place) { return place.first == name; });
    const int place = given == places.end() ? GENERAL_PLACE : given->second;
    const std::string currentDir = current.substr(0, current.find_last_of('/'));
    const bool inGeneralUse = currentDir == WALLPAPER_FIXED_DIRS[0] || currentDir == WALLPAPER_FIXED_DIRS[1];
    std::string targetDir;
    if (place == GENERAL_PLACE) {
      if (inGeneralUse) continue;
      targetDir = WALLPAPER_DIR;
    } else if (place == OFF_PLACE) {
      targetDir = WALLPAPER_FIXED_DIRS[2];
    } else if (place >= 1 && place <= wallpaper_slots::SLOT_COUNT) {
      targetDir = wallpaper_slots::dirOf(place - 1);
    } else {
      continue;
    }
    if (targetDir == currentDir) continue;
    Storage.mkdir(targetDir.c_str());
    const std::string target = targetDir + "/" + name;
    if (Storage.rename(current.c_str(), target.c_str())) {
      sleepImageChanged(current.c_str());
    } else {
      LOG_ERR("LSYNC", "Wallpaper layout: could not move an image to %s", targetDir.c_str());
    }
  }

  // After the moves: the chosen image is named by where it now is.
  fixed_sleep_image::setPath(fixedName.empty() ? std::string() : findWallpaperOnCard(fixedName));
  wallpaper_layout::storeOrderAndTransparentTonesAsAgreedAt(slotsFirst, static_cast<uint8_t>(transparentTones), changedAt);
}

// The folder of every reading font family on the card, as (family name, folder path).
std::vector<std::pair<std::string, std::string>> fontFamilyDirsOnCard() {
  std::vector<std::pair<std::string, std::string>> families;
  char name[128];
  for (const char* fontDir : FONT_DIRS) {
    auto dir = Storage.open(fontDir);
    if (!dir || !dir.isDirectory()) continue;
    for (auto entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
      if (!entry.isDirectory()) continue;
      entry.getName(name, sizeof(name));
      if (name[0] == '\0' || name[0] == '.') continue;
      families.emplace_back(name, std::string(fontDir) + "/" + name);
    }
  }
  std::sort(families.begin(), families.end());
  return families;
}

// The record of font supplements (see FETCHED_FONT_SUPPLEMENTS_PATH) is read from the card a line
// at a time and written a line at a time, never held whole: the files of every family on the card
// are many, and this runs while the connection has the memory.

// Puts the version and the families of the record's first line in `version` and `families`; both
// stay empty when there is no record.
void readFontSupplementRecordHeader(std::string& version, std::string& families) {
  LineReader record;
  std::string line;
  if (!record.open(FETCHED_FONT_SUPPLEMENTS_PATH) || !record.readNextLine(line)) return;
  std::string_view fields[3];
  if (!splitFields(line, fields, 3) || fields[0] != "V") return;
  version = std::string(fields[1]);
  families = std::string(fields[2]);
}

// The content version the record at `recordPath` holds for the supplement `supplementPath`
// ("<family>/<file name>"), or empty when it holds none.
std::string recordedFontSupplementVersion(const char* recordPath, const std::string& supplementPath) {
  LineReader record;
  std::string line;
  if (!record.open(recordPath)) return {};
  while (record.readNextLine(line)) {
    std::string_view fields[3];
    if (splitFields(line, fields, 3) && fields[0] == "Y" && fields[2] == supplementPath) return std::string(fields[1]);
  }
  return {};
}

bool appendLineToFile(const char* path, const std::string& line) {
  HalFile file = Storage.open(path, O_WRONLY | O_CREAT | O_APPEND);
  const bool written = file.isOpen() && file.write(line.data(), line.size()) == line.size() && file.write("\n", 1) == 1;
  if (file.isOpen()) file.close();
  return written;
}

std::string localTimeText() {
  struct tm now;
  if (!halClock.localTime(now)) return {};
  char text[20];
  strftime(text, sizeof(text), "%Y-%m-%d %H:%M", &now);
  return text;
}

// Asks the station to join its network again and waits for that, WIFI_REJOIN_WAIT_MS at most.
// Returns true when the network is joined again; power save is then off again as well.
bool rejoinWifiAndWait() {
  WiFi.reconnect();
  const unsigned long startedAt = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - startedAt < WIFI_REJOIN_WAIT_MS) delay(250);
  if (WiFi.status() != WL_CONNECTED) return false;
  WiFi.setSleep(false);
  return true;
}

}  // namespace

struct Session::Impl {
  freeink::SecureHttpClient client;
  std::string baseUrl;
  pluginhttp::Headers headers;

  // Body of a GET as text; false with `error` set unless the answer is 200.
  bool getText(const std::string& relative, const size_t cap, String& out, std::string& error) {
    const int status = pluginhttp::request(&client, baseUrl + relative, "GET", "", headers, out, cap);
    if (status == 200) return true;
    error = "HTTP " + std::to_string(status) + " " + relative.substr(0, relative.find('/') + 1);
    return false;
  }

  // Fetches `relative` into `sdPath` in pieces of FILE_PIECE_BYTES, each its own ranged request
  // on the one connection, written to a part file that is swapped in only when complete.
  //
  // Why pieces: the memory a TLS record takes to receive is the size of the record, and a server
  // may send records of up to 16 KB once a response is large enough to fill them. A response no
  // larger than a piece cannot be sent in a record larger than a piece. Without TLS the limit is
  // the same in another form: a whole file sent at once arrives faster than it can be written to
  // the card, and what waits to be written sits in memory until none is left. A piece is all that
  // can be waiting.
  //
  // A piece that fails is asked for again on a fresh connection, MAX_PIECE_FAILURES times in a
  // row at most: after a pause while the network is still joined, or once the network is joined
  // again when it was lost. `isCancelRequested` is asked now and then between pieces.
  //
  // `expectedVersion` is the content version the server lists for the file: the first hex digits
  // of its SHA-256. The part file is read back from the card and has to hash to it before it is
  // swapped in; one that does not is thrown away and fetched again, MAX_CONTENT_FAILURES times at
  // most. An empty `expectedVersion` skips the check.
  bool fetchToFile(const std::string& relative, const std::string& sdPath, const uint32_t expectedSize,
                   const std::string_view expectedVersion, const std::function<bool()>& isCancelRequested,
                   std::string& error) {
    const size_t slash = sdPath.find_last_of('/');
    if (slash != std::string::npos && slash > 0) Storage.mkdir(sdPath.substr(0, slash).c_str());
    const std::string partPath = sdPath + PART_SUFFIX;
    for (int contentFailures = 0;; ++contentFailures) {
      if (!fetchToPartFile(relative, partPath, expectedSize, isCancelRequested, error)) {
        Storage.remove(partPath.c_str());
        return false;
      }
      if (expectedVersion.empty() || isFileOfContentVersion(partPath, expectedVersion)) break;
      Storage.remove(partPath.c_str());
      LOG_ERR("LSYNC", "Content of %s differs from the server's (attempt %d)", sdPath.c_str(), contentFailures + 1);
      if (contentFailures + 1 >= MAX_CONTENT_FAILURES) {
        error = "content differs " + sdPath;
        return false;
      }
    }
    if (!Storage.replaceFile(partPath.c_str(), sdPath.c_str())) {
      Storage.remove(partPath.c_str());
      error = "write " + sdPath;
      return false;
    }
    return true;
  }

  // True when the file at `path` hashes (SHA-256) to a value whose hex digits begin with `version`.
  static bool isFileOfContentVersion(const std::string& path, const std::string_view version) {
    HalFile file;
    if (!Storage.openFileForRead("LSYNC", path, file)) return false;
    wc_Sha256 sha;
    if (wc_InitSha256(&sha) != 0) {
      file.close();
      return false;
    }
    uint8_t buffer[512];
    int length = 0;
    bool hashed = true;
    while (hashed && (length = file.read(buffer, sizeof(buffer))) > 0) {
      hashed = wc_Sha256Update(&sha, buffer, static_cast<word32>(length)) == 0;
    }
    file.close();
    uint8_t hash[32];
    hashed = wc_Sha256Final(&sha, hash) == 0 && hashed && length == 0;
    wc_Sha256Free(&sha);
    if (!hashed || version.size() > sizeof(hash) * 2) return false;
    char hex[sizeof(hash) * 2 + 1];
    for (size_t i = 0; i < sizeof(hash); i++) snprintf(hex + 2 * i, 3, "%02x", hash[i]);
    return std::string_view(hex, version.size()) == version;
  }

  // Writes the whole of `relative` to `partPath`. False when it could not be fetched in full or
  // the fetch was cancelled; what `partPath` then holds is of no use.
  bool fetchToPartFile(const std::string& relative, const std::string& partPath, const uint32_t expectedSize,
                       const std::function<bool()>& isCancelRequested, std::string& error) {
    const std::string url = baseUrl + relative;
    uint32_t offset = 0;
    {
      HalFile part;
      if (!Storage.openFileForWrite("LSYNC", partPath, part)) {
        error = "write " + partPath;
        return false;
      }
      int failuresInARow = 0;
      unsigned long lastAskedAt = millis();
      while (offset < expectedSize) {
        const uint32_t pieceBytes = std::min<uint32_t>(FILE_PIECE_BYTES, expectedSize - offset);
        pluginhttp::Headers requestHeaders = headers;
        requestHeaders.emplace_back("Range",
                                    "bytes=" + std::to_string(offset) + "-" + std::to_string(offset + pieceBytes - 1));
        uint32_t received = 0;
        bool written = true;
        bool complete = false;
        const int status = pluginhttp::requestStream(
            &client, url, "GET", "", requestHeaders,
            [](const int answer, const pluginhttp::Headers&, long) { return answer == 206 || answer == 200; },
            [&](const uint8_t* data, const size_t length) {
              if (part.write(data, length) != length) {
                written = false;
                return false;
              }
              received += static_cast<uint32_t>(length);
              return true;
            },
            complete);
        if (!written) {
          error = "write " + partPath;
          break;
        }
        if ((status == 206 || status == 200) && complete && received == pieceBytes) {
          offset += pieceBytes;
          failuresInARow = 0;
        } else {
          if (++failuresInARow > MAX_PIECE_FAILURES) {
            error = "HTTP " + std::to_string(status) + " at " + std::to_string(offset) + "/" +
                    std::to_string(expectedSize) + " heap " + std::to_string(ESP.getMaxAllocHeap());
            break;
          }
          client.end();
          part.seek(offset);
          if (WiFi.status() == WL_CONNECTED) {
            delay(PIECE_RETRY_PAUSE_MS);
          } else if (!rejoinWifiAndWait()) {
            error = "WiFi lost at " + std::to_string(offset) + "/" + std::to_string(expectedSize);
            break;
          }
        }
        if (millis() - lastAskedAt >= CANCEL_CHECK_INTERVAL_MS) {
          lastAskedAt = millis();
          if (isCancelRequested()) break;
        }
      }
      // Closed here, before the file is read back, renamed or removed. A file that did not reach
      // the card is not a fetched file.
      const bool partSynced = part.sync();
      if (!part.close() || !partSynced) {
        error = "write " + partPath;
        return false;
      }
    }
    return offset == expectedSize;
  }

  // Sends the positions in `body` (one "<spine> <page> <total> <offset or -> <path>" per line).
  bool postPositions(const std::string& body, std::string& error) {
    String answer;
    const int status = pluginhttp::request(&client, baseUrl + "progress/", "POST", body, headers, answer, MAX_STATUS_BYTES);
    if (status == 200) return true;
    error = "HTTP " + std::to_string(status) + " progress/";
    return false;
  }

  // Hands the reading log (util/ReadingLog.h) to the server and removes it once the server has all
  // of it. The server keeps how many bytes of this log it has taken: it is asked first, and only
  // what lies after that is sent, POSITION_BATCH_BYTES of lines at a time, each batch with the bytes
  // of the file it covers. Lines that are not whole (a power cut while one was written) are left
  // out. True when there is no log. False with `error` set when a step failed; the log then stays
  // and the next time goes on from what the server took. `stretchesNotCounted` is raised by the
  // stretches the server took without counting them.
  // `isStopRequested` is told, before every batch, how many of the stretches to send have gone; when
  // it answers true the rest is not sent, the log stays, and the result is false with `error` empty.
  bool reportReadingLogAndRemoveIt(const std::function<bool(int done, int total)>& isStopRequested,
                                   int& stretchesNotCounted, std::string& error) {
    if (!Storage.exists(reading_log::LOG_PATH)) return true;
    std::string id;
    if (!reading_log::readLogIdOrRewriteLogWithNewId(id)) {
      error = std::string("write ") + reading_log::LOG_PATH;
      return false;
    }
    const std::string logUrl = "reading_log/" + id + "/";
    String taken;
    if (!getText(logUrl, MAX_STATUS_BYTES, taken, error)) return false;
    unsigned long takenBytes = 0;
    if (sscanf(taken.c_str(), "O %lu", &takenBytes) != 1) {
      error = "answer of reading_log/";
      return false;
    }
    LineReader log;
    if (!log.open(reading_log::LOG_PATH)) {
      error = std::string("read ") + reading_log::LOG_PATH;
      return false;
    }
    size_t batchStart = takenBytes;
    int total = 0;
    int sentCount = 0;
    if (batchStart < log.fileSize()) {
      std::string line;
      log.seekToLineAt(batchStart);
      while (log.readNextLine(line)) {
        if (isReadingLogLine(line)) total++;
      }
      log.seekToLineAt(batchStart);
      std::string body;
      // Sends the stretches gathered in `body`, which are those of the file from `batchStart` to
      // where the reader stands.
      const auto sendBody = [&]() {
        const size_t batchEnd = log.offsetOfNextLine();
        String answer;
        const int status = pluginhttp::request(
            &client, baseUrl + logUrl + std::to_string(batchStart) + "/" + std::to_string(batchEnd) + "/", "POST", body,
            headers, answer, MAX_STATUS_BYTES);
        body.clear();
        if (status != 200) {
          error = "HTTP " + std::to_string(status) + " reading_log/";
          return false;
        }
        int counted = 0;
        int seconds = 0;
        int notCounted = 0;
        sscanf(answer.c_str(), "OK %d %d %d", &counted, &seconds, &notCounted);
        stretchesNotCounted += notCounted;
        batchStart = batchEnd;
        return true;
      };
      int lineCount = 0;
      while (log.readNextLine(line)) {
        if (!isReadingLogLine(line)) continue;
        body += line;
        body += '\n';
        lineCount++;
        if (body.size() < POSITION_BATCH_BYTES) continue;
        if (isStopRequested(sentCount, total)) return false;
        if (!sendBody()) return false;
        sentCount = lineCount;
      }
      if (!body.empty()) {
        if (isStopRequested(sentCount, total)) return false;
        if (!sendBody()) return false;
      }
    }
    log.close();
    Storage.remove(reading_log::LOG_PATH);
    LOG_INF("LSYNC", "Reading log %s: server had %lu bytes, %d stretches handed in, %d not counted", id.c_str(),
            takenBytes, total, stretchesNotCounted);
    return true;
  }

  // Hands the layout of the sleep images (util/WallpaperLayout.h), as `layoutText`, to the server,
  // which takes it as its own. `wallpapersVersion` and `changedAt` become what the server then
  // answers with: the version of its set of images and the time it kept as the layout's last change.
  // False with `error` set when the server did not take it.
  bool postWallpaperLayout(const std::string& layoutText, std::string& wallpapersVersion, int64_t& changedAt,
                           std::string& error) {
    String answer;
    const int status =
        pluginhttp::request(&client, baseUrl + "wallpaper_layout/", "POST", layoutText, headers, answer, MAX_STATUS_BYTES);
    char version[32];
    long long keptChangedAt = 0;
    if (status != 200 || sscanf(answer.c_str(), "OK %31s %lld", version, &keptChangedAt) != 2) {
      error = "HTTP " + std::to_string(status) + " wallpaper_layout/";
      return false;
    }
    wallpapersVersion = version;
    changedAt = keptChangedAt;
    return true;
  }

  // Asks the server for its summary of reading time and keeps the answer on the card as it came
  // (util/ReadingStats.h reads it). False with `error` set when the server did not answer or the card
  // did not take the file.
  bool fetchReadingTimeSummaryAndStoreIt(std::string& error) {
    String text;
    if (!getText("reading_time/", MAX_LIST_BYTES, text, error)) return false;
    const bool stored = Storage.writeFile(reading_stats::SUMMARY_PATH, text);
    if (!stored) error = std::string("write ") + reading_stats::SUMMARY_PATH;
    return stored;
  }

  // Position lines gathered for the server, sent whenever POSITION_BATCH_BYTES of them have gathered.
  struct PositionReport {
    std::string body;
    int lineCount = 0;
  };

  // Adds a position to the report and sends the report when it has grown large. False with `error`
  // set when the server did not take it.
  bool addToPositionReportAndSendWhenLarge(PositionReport& report, const std::string& path, const LocalPosition& position,
                                           std::string& error) {
    report.body += std::to_string(position.spine) + " " + std::to_string(position.page) + " " +
                   std::to_string(position.total) + " " + (position.hasOffset ? std::to_string(position.offset) : "-") +
                   " " + path + "\n";
    report.lineCount++;
    if (report.body.size() < POSITION_BATCH_BYTES) return true;
    const bool sent = postPositions(report.body, error);
    report.body.clear();
    return sent;
  }

  // Goes through a book's record a line at a time and writes it anew. For each recorded file:
  //   - with `wanted` given, a file the server's list no longer has is removed from the card and left
  //     out of the record;
  //   - a position another device reported for it is taken over;
  //   - otherwise, a position that moved on the card since it was last reported is reported and recorded.
  // The new record takes the old one's place only when the server took every report; false with
  // `outcome.error` set otherwise.
  bool rewriteRecordAndRemoveUnlistedFilesAndTakeAndReportPositions(const uint32_t bookId, PathLineFinder* wanted,
                                                                    const std::vector<ServerPosition>& elsewhere,
                                                                    Outcome& outcome, bool& libraryChanged) {
    const std::string recordPath = fetchedListPathOf(bookId);
    LineReader record;
    if (!record.open(recordPath)) return true;
    const std::string rewrittenPath = recordPath + REWRITTEN_SUFFIX;
    // The new record is begun only at the first line that differs from the old one, so a book with
    // nothing to change writes nothing to the card. Until then the lines passed are only counted.
    HalFile rewritten;
    bool rewriting = false;
    int linesPassedUnchanged = 0;
    PositionReport report;
    RecordedFile file;
    std::string line;
    std::string wantedLine;
    int removedCount = 0;
    int takenCount = 0;
    bool reported = true;
    bool written = true;
    const auto beginRewritingWithTheLinesPassed = [&]() {
      if (rewriting) return;
      rewriting = true;
      if (!Storage.openFileForWrite("LSYNC", rewrittenPath, rewritten)) {
        written = false;
        return;
      }
      LineReader passed;
      passed.open(recordPath);
      std::string passedLine;
      RecordedFile passedFile;
      int copied = 0;
      while (copied < linesPassedUnchanged && passed.readNextLine(passedLine)) {
        if (!parseRecordLine(passedLine, passedFile)) continue;
        written = writeLine(rewritten, passedLine) && written;
        copied++;
      }
    };
    while (reported && written && record.readNextLine(line)) {
      if (!parseRecordLine(line, file)) continue;
      if (wanted && !wanted->find(file.path, wantedLine)) {
        beginRewritingWithTheLinesPassed();
        removeBookFile(sdPathOf(file.path));
        removedCount++;
        continue;
      }
      bool changed = false;
      if (takePositionReportedElsewhereAndRecordIt(file, elsewhere)) {
        takenCount++;
        changed = true;
      } else {
        const LocalPosition local = readLocalPosition(sdPathOf(file.path));
        if (local.present && (file.spine != local.spine || file.page != local.page || file.total != local.total)) {
          reported = addToPositionReportAndSendWhenLarge(report, file.path, local, outcome.error);
          file.spine = local.spine;
          file.page = local.page;
          file.total = local.total;
          changed = true;
        }
      }
      if (changed) beginRewritingWithTheLinesPassed();
      if (!rewriting) {
        linesPassedUnchanged++;
        continue;
      }
      written = writeLine(rewritten, recordLineOf(file)) && written;
    }
    if (reported && written && !report.body.empty()) reported = postPositions(report.body, outcome.error);
    if (rewriting) rewritten.close();
    record.close();
    // Files are gone from the card and positions are on it whether or not the reports went through.
    outcome.booksDeleted += removedCount;
    outcome.positionsRestored += takenCount;
    if (removedCount > 0) libraryChanged = true;
    if (!reported || !written) {
      if (rewriting) Storage.remove(rewrittenPath.c_str());
      if (reported) outcome.error = "write " + rewrittenPath;
      return false;
    }
    outcome.positionsReported += report.lineCount;
    if (!rewriting) return true;
    if (Storage.replaceFile(rewrittenPath.c_str(), recordPath.c_str())) return true;
    Storage.remove(rewrittenPath.c_str());
    outcome.error = "write " + recordPath;
    return false;
  }

  // Reports the positions of the files the server lists for a book that sit on the card without being
  // in the book's record. False with `outcome.error` set when the server did not take them.
  bool reportPositionsOfListedFilesNotRecorded(const uint32_t bookId, Outcome& outcome) {
    LineReader wanted;
    if (!wanted.open(WANTED_LIST_PATH)) return true;
    PathLineFinder record;
    record.open(fetchedListPathOf(bookId), pathOfRecordLine);
    PositionReport report;
    std::string line;
    std::string recordLine;
    while (wanted.readNextLine(line)) {
      const std::string path(pathOfWantedLine(line));
      if (path.empty() || record.find(path, recordLine)) continue;
      const LocalPosition local = readLocalPosition(sdPathOf(path));
      if (!local.present) continue;
      if (!addToPositionReportAndSendWhenLarge(report, path, local, outcome.error)) return false;
    }
    if (!report.body.empty() && !postPositions(report.body, outcome.error)) return false;
    outcome.positionsReported += report.lineCount;
    return true;
  }

  // Fetches the server's list of a book's files into WANTED_LIST_PATH, BOOK_FILES_PER_PAGE files at a
  // time, keeping its F and P lines. `fileCount` is how many files it lists; `hasPositions` whether it
  // holds any position; `bookFolder` the folder of its first file as the server names it. False with
  // `error` set when a page could not be fetched or written.
  bool fetchWantedList(const uint32_t bookId, int& fileCount, bool& hasPositions, std::string& bookFolder,
                       std::string& error) {
    Storage.mkdir(FETCHED_DIR);
    HalFile list;
    if (!Storage.openFileForWrite("LSYNC", WANTED_LIST_PATH, list)) {
      error = std::string("write ") + WANTED_LIST_PATH;
      return false;
    }
    fileCount = 0;
    hasPositions = false;
    bool written = true;
    int after = 0;
    while (true) {
      String text;
      if (!getText("book/" + std::to_string(bookId) + "/?after=" + std::to_string(after) +
                       "&limit=" + std::to_string(BOOK_FILES_PER_PAGE),
                   MAX_LIST_BYTES, text, error)) {
        return false;
      }
      int next = after;
      forEachLine(std::string_view(text.c_str(), text.length()), [&](const std::string_view line) {
        if (line.rfind("M ", 0) == 0) {
          next = toInt(line.substr(2));
          return;
        }
        if (bookFolder.empty()) {
          const std::string_view path = pathOfWantedLine(line);
          const size_t slash = path.find_last_of('/');
          if (slash != std::string_view::npos) bookFolder = std::string(path.substr(0, slash));
        }
        const bool isFile = line.rfind("F ", 0) == 0;
        const bool isPosition = line.rfind("P ", 0) == 0;
        if (!isFile && !isPosition) return;
        if (isFile) fileCount++;
        if (isPosition) hasPositions = true;
        written = writeLine(list, std::string(line)) && written;
      });
      if (next <= after) break;
      after = next;
    }
    list.close();
    if (written) return true;
    error = std::string("write ") + WANTED_LIST_PATH;
    return false;
  }
};

Session::Session(std::string baseUrl) : impl_(std::make_unique<Impl>()) {
  impl_->baseUrl = std::move(baseUrl);
  impl_->headers.emplace_back("X-Device", deviceCode());
}

Session::~Session() = default;

bool hasMemoryForConnection() {
  return ESP.getFreeHeap() >= HttpDownloader::MIN_TLS_FREE_HEAP &&
         ESP.getMaxAllocHeap() >= HttpDownloader::MIN_TLS_MAX_ALLOC;
}

bool Session::fetchStatusAndLatestBooks(ServerStatus& status, std::vector<LatestBook>& latest, std::string& error) {
  String text;
  if (!impl_->getText("status/", MAX_STATUS_BYTES, text, error)) return false;
  std::string_view fields[8];
  std::string_view line(text.c_str(), text.length());
  if (const size_t end = line.find('\n'); end != std::string_view::npos) line = line.substr(0, end);
  if (!splitFields(line, fields, 8) || fields[0] != "v1") {
    error = "status?";
    return false;
  }
  status.shelfVersion = std::string(fields[1]);
  status.changedAt = std::string(fields[2]);
  status.bookCount = toInt(fields[3]);
  status.wallpapersVersion = std::string(fields[4]);
  status.invoiceCarrier = fields[5] == "-" ? std::string() : std::string(fields[5]);
  status.positionsVersion = std::string(fields[6]);
  status.fontSupplementsVersion = std::string(fields[7]);

  if (!impl_->getText("latest/", MAX_LIST_BYTES, text, error)) return false;
  latest.clear();
  forEachLine(std::string_view(text.c_str(), text.length()), [&latest](const std::string_view latestLine) {
    std::string_view parts[4];
    if (latestLine.rfind("L ", 0) != 0 || !splitFields(latestLine, parts, 4)) return;
    latest.push_back(LatestBook{std::string(parts[1]), std::string(parts[3])});
  });
  return true;
}

Outcome Session::syncAndSaveState(const ServerStatus& status, const ProgressCallback& onProgress) {
  Outcome outcome;
  auto& store = LIBRARY_SYNC;
  bool libraryChanged = false;

  // The book being worked on, for the progress reports; empty and 0 between books.
  std::string currentTitle;
  int currentNumber = 0;
  int currentCount = 0;
  const auto isStopRequested = [&](const Step step, const int done, const int total, const char* name) {
    if (onProgress(Progress{step, done, total, name, currentTitle.c_str(), currentNumber, currentCount})) {
      return false;
    }
    outcome.cancelled = true;
    return true;
  };
  // The lists of books of this sync, see BOOKS_ON_SERVER_PATH. What an earlier sync left is removed.
  IdRecordFile booksOnServer(BOOKS_ON_SERVER_PATH, sizeof(uint32_t));
  IdRecordFile changedBookIds(CHANGED_BOOK_IDS_PATH, sizeof(uint32_t));
  HalFile changedBooksFile;
  booksOnServer.closeAndRemoveFile();
  changedBookIds.closeAndRemoveFile();
  const auto finish = [&]() {
    booksOnServer.closeAndRemoveFile();
    changedBookIds.closeAndRemoveFile();
    if (changedBooksFile) changedBooksFile.close();
    if (Storage.exists(CHANGED_BOOKS_PATH)) Storage.remove(CHANGED_BOOKS_PATH);
    store.closeBookVersions();
    if (libraryChanged) library::markLibraryIndexDirty();
    store.saveToFile();
    return outcome;
  };

  // ---- Settings the server hands over. A code the barcode cannot draw is not taken.
  if (status.invoiceCarrier != store.invoiceCarrier && code39::canEncode(status.invoiceCarrier)) {
    store.invoiceCarrier = status.invoiceCarrier;
    store.saveToFile();
  }

  // ---- The reading log, whether or not anything changed on the server, and then the server's
  // summary of reading time, which by now counts what the log held.
  if (!impl_->reportReadingLogAndRemoveIt(
          [&](const int done, const int total) { return isStopRequested(Step::ReportingReadingTime, done, total, ""); },
          outcome.readingStretchesNotCounted, outcome.error)) {
    return finish();
  }
  if (!impl_->fetchReadingTimeSummaryAndStoreIt(outcome.error)) return finish();

  // ---- Reading positions other devices reported. They are applied book by book below, before this
  // device reports its own; the version is kept only once the whole sync went through.
  std::vector<ServerPosition> positionsElsewhere;
  std::string positionsElsewhereVersion = status.positionsVersion;
  if (status.positionsVersion != store.positionsVersion && status.positionsVersion != "-") {
    String text;
    if (!impl_->getText("positions/", MAX_LIST_BYTES, text, outcome.error)) return finish();
    forEachLine(std::string_view(text.c_str(), text.length()), [&](const std::string_view line) {
      if (line.rfind("V ", 0) == 0) {
        positionsElsewhereVersion = std::string(line.substr(2));
      } else if (ServerPosition position; parsePositionLine(line, position)) {
        positionsElsewhere.push_back(std::move(position));
      }
    });
  }

  // ---- Which books changed on the server, and which it no longer has.
  // How many books are in the list of books to work on, and how many of them were known before.
  int changedBookCount = 0;
  int changedKnownBookCount = 0;
  Storage.mkdir(FETCHED_DIR);
  bool bookListsWritten = Storage.openFileForWrite("LSYNC", CHANGED_BOOKS_PATH, changedBooksFile);
  const auto appendChangedBook = [&](const ChangedBook& book) {
    bookListsWritten = bookListsWritten && writeLine(changedBooksFile, changedBookLineOf(book));
    changedBookCount++;
  };
  const bool shelfChanged = status.shelfVersion != store.shelfVersion;
  if (shelfChanged) {
    int booksListedCount = 0;
    uint32_t after = 0;
    for (bool more = true; more;) {
      more = false;
      String text;
      const std::string request = "books/?after=" + std::to_string(after) + "&limit=" + std::to_string(BOOKS_PER_PAGE);
      if (!impl_->getText(request, MAX_LIST_BYTES, text, outcome.error)) return finish();
      forEachLine(std::string_view(text.c_str(), text.length()), [&](const std::string_view line) {
        std::string_view fields[6];
        if (line.rfind("B ", 0) == 0 && splitFields(line, fields, 6)) {
          const uint32_t id = toUnsigned(fields[1]);
          const uint32_t version = toUnsigned(fields[2]);
          const std::string readingDisplay = fields[4] == "-" ? std::string() : std::string(fields[4]);
          bookListsWritten = bookListsWritten && booksOnServer.put(&id);
          booksListedCount++;
          // The naming of the place goes to the book's folder right away, for every book that has one:
          // it is the book list's to say, whether or not the book itself changed.
          const std::string folder = folderOfFirstRecordedFile(id);
          if (!folder.empty()) reading_display::storeForFolder(sdPathOf(folder), readingDisplay);
          uint32_t versionHere = 0;
          const bool known = store.findVersionOfBook(id, versionHere);
          if (versionHere != version) {
            appendChangedBook(ChangedBook{id, version, std::string(fields[5]), toInt(fields[3]), readingDisplay, true});
            bookListsWritten = bookListsWritten && changedBookIds.put(&id);
            if (known) changedKnownBookCount++;
          }
        } else if (line.rfind("M ", 0) == 0) {
          after = toUnsigned(line.substr(2));
          more = true;
        }
      });
    }
    // A book list that does not hold as many books as the status said was not read right. Nothing may
    // be removed on the strength of it: every book missing from it would count as dropped.
    if (booksListedCount != status.bookCount) {
      outcome.error = "books " + std::to_string(booksListedCount) + "/" + std::to_string(status.bookCount);
      return finish();
    }
    if (!bookListsWritten) {
      outcome.error = std::string("write ") + BOOKS_ON_SERVER_PATH;
      return finish();
    }
    // Books the server dropped: remove what was fetched of them. From the last known book to the
    // first, so that forgetting one moves only books already looked at.
    for (uint32_t index = store.bookCount(); index-- > 0;) {
      uint32_t bookId = 0;
      uint32_t versionHere = 0;
      if (!store.readBookAt(index, bookId, versionHere)) {
        outcome.error = "read book versions";
        return finish();
      }
      if (booksOnServer.contains(bookId)) continue;
      if (!foldJournalIntoRecord(bookId)) {
        outcome.error = "write " + fetchedListPathOf(bookId);
        return finish();
      }
      LineReader record;
      record.open(fetchedListPathOf(bookId));
      std::string line;
      while (record.readNextLine(line)) {
        const std::string path(pathOfRecordLine(line));
        if (path.empty()) continue;
        removeBookFile(sdPathOf(path));
        outcome.booksDeleted++;
        libraryChanged = true;
      }
      record.close();
      Storage.remove(fetchedListPathOf(bookId).c_str());
      store.forgetBook(bookId);
    }
  }

  // ---- Books that did not change: report positions that moved. One whose position was reported
  // before but is gone from the card joins the changed ones, so it is taken back from the server.
  const uint32_t knownBookCount = store.bookCount();
  const int unchangedBookCount = static_cast<int>(knownBookCount) - changedKnownBookCount;
  int unchangedBooksDone = 0;
  for (uint32_t index = 0; index < knownBookCount; ++index) {
    uint32_t bookId = 0;
    uint32_t versionHere = 0;
    if (!store.readBookAt(index, bookId, versionHere)) {
      outcome.error = "read book versions";
      return finish();
    }
    if (changedBookIds.contains(bookId)) continue;
    if (isStopRequested(Step::ReportingPositions, unchangedBooksDone, unchangedBookCount, "")) {
      return finish();
    }
    unchangedBooksDone++;
    if (!foldJournalIntoRecord(bookId)) {
      outcome.error = "write " + fetchedListPathOf(bookId);
      return finish();
    }
    bool positionLost = false;
    int recordedCount = 0;
    {
      LineReader record;
      record.open(fetchedListPathOf(bookId));
      RecordedFile file;
      std::string line;
      while (record.readNextLine(line)) {
        if (!parseRecordLine(line, file)) continue;
        recordedCount++;
        if (file.spine != NO_POSITION && !readLocalPosition(sdPathOf(file.path)).present) positionLost = true;
      }
    }
    if (positionLost) {
      // The book list names only books whose version changed; this one is named by its folder.
      const std::string folder = folderOfFirstRecordedFile(bookId);
      appendChangedBook(ChangedBook{bookId, versionHere, folder.substr(folder.find_last_of('/') + 1), recordedCount});
      continue;
    }
    if (!impl_->rewriteRecordAndRemoveUnlistedFilesAndTakeAndReportPositions(bookId, nullptr, positionsElsewhere, outcome,
                                                                             libraryChanged)) {
      return finish();
    }
  }

  // ---- Changed books, one at a time: positions first, then the files.
  bool booksComplete = true;
  if (changedBooksFile) changedBooksFile.close();
  if (!bookListsWritten) {
    outcome.error = std::string("write ") + CHANGED_BOOKS_PATH;
    return finish();
  }
  LineReader changedBooks;
  changedBooks.open(CHANGED_BOOKS_PATH);
  std::string changedBookLine;
  int bookIndex = -1;
  while (changedBooks.readNextLine(changedBookLine)) {
    ChangedBook book;
    if (!parseChangedBookLine(changedBookLine, book)) continue;
    bookIndex++;
    currentTitle = book.title;
    currentNumber = bookIndex + 1;
    currentCount = changedBookCount;
    if (isStopRequested(Step::CheckingBooks, bookIndex, changedBookCount, "")) {
      booksComplete = false;
      break;
    }
    if (!foldJournalIntoRecord(book.id)) {
      outcome.error = "write " + fetchedListPathOf(book.id);
      return finish();
    }
    int wantedCount = 0;
    bool serverHasPositions = false;
    std::string bookFolder;
    if (!impl_->fetchWantedList(book.id, wantedCount, serverHasPositions, bookFolder, outcome.error)) return finish();
    // A book fetched for the first time had no folder yet when the book list was read.
    if (book.readingDisplayKnown && !bookFolder.empty()) {
      reading_display::storeForFolder(sdPathOf(bookFolder), book.readingDisplay);
    }
    // Known from here on, so its files are found again even if this sync stops halfway.
    if (store.versionOfBook(book.id) == 0) store.setVersionOfBook(book.id, 0);

    // Files fetched earlier that the server no longer lists are removed. Positions go out before any
    // file is replaced: of files fetched earlier, and of listed files that already sit on the card.
    {
      PathLineFinder wantedFinder;
      wantedFinder.open(WANTED_LIST_PATH, pathOfWantedLine);
      if (!impl_->rewriteRecordAndRemoveUnlistedFilesAndTakeAndReportPositions(book.id, &wantedFinder, positionsElsewhere,
                                                                               outcome, libraryChanged)) {
        return finish();
      }
    }
    if (!impl_->reportPositionsOfListedFilesNotRecorded(book.id, outcome)) return finish();

    // Which of the listed files have to be fetched, one flag per listed file in the list's order: the
    // count is known before the first one is fetched.
    std::vector<bool> filesToFetch;
    filesToFetch.reserve(wantedCount);
    int filesToFetchCount = 0;
    {
      LineReader wanted;
      wanted.open(WANTED_LIST_PATH);
      PathLineFinder record;
      record.open(fetchedListPathOf(book.id), pathOfRecordLine);
      WantedBookFile file;
      RecordedFile known;
      std::string line;
      std::string foundLine;
      while (wanted.readNextLine(line)) {
        if (!parseWantedLine(line, file)) continue;
        const bool upToDate = record.find(file.path, foundLine) && parseRecordLine(foundLine, known) &&
                              known.version == file.version && Storage.exists(sdPathOf(file.path).c_str());
        filesToFetch.push_back(!upToDate);
        if (!upToDate) filesToFetchCount++;
      }
    }

    // The listed files in turn. What changes for a file goes to the journal as a record line.
    bool bookComplete = true;
    int filesFetched = 0;
    {
      LineReader wanted;
      wanted.open(WANTED_LIST_PATH);
      PathLineFinder record;
      record.open(fetchedListPathOf(book.id), pathOfRecordLine);
      PathLineFinder serverPositions;
      if (serverHasPositions) serverPositions.open(WANTED_LIST_PATH, pathOfPositionLine);
      // The journal is created at the first change, so a book with nothing to change leaves the card alone.
      HalFile journal;
      bool journalOpen = false;
      WantedBookFile file;
      RecordedFile known;
      std::string line;
      std::string foundLine;
      int fileIndex = -1;
      while (wanted.readNextLine(line)) {
        if (!parseWantedLine(line, file)) continue;
        fileIndex++;
        const std::string sdPath = sdPathOf(file.path);
        const bool recorded = record.find(file.path, foundLine) && parseRecordLine(foundLine, known);
        if (!recorded) {
          known = RecordedFile{};
          known.path = file.path;
        }
        bool changed = false;
        if (filesToFetch[fileIndex]) {
          const size_t slash = file.path.find_last_of('/');
          const char* fileName = file.path.c_str() + (slash == std::string::npos ? 0 : slash + 1);
          if (isStopRequested(Step::FetchingBooks, filesFetched, filesToFetchCount, fileName)) {
            bookComplete = false;
            break;
          }
          const LocalPosition position = readLocalPosition(sdPath);
          const auto isCancelRequestedDuringFile = [&]() {
            return isStopRequested(Step::FetchingBooks, filesFetched, filesToFetchCount, fileName);
          };
          if (!impl_->fetchToFile("file/" + encodedPath(file.path), sdPath, file.size, file.version.text,
                                  isCancelRequestedDuringFile, outcome.error)) {
            if (outcome.cancelled) outcome.error.clear();
            bookComplete = false;
            break;
          }
          clearBookCache(sdPath);
          if (position.present) {
            writeLocalPosition(sdPath, position.raw, position.length);
            known.spine = position.spine;
            known.page = position.page;
            known.total = position.total;
          }
          known.version = file.version;
          changed = true;
          filesFetched++;
          outcome.booksFetched++;
          libraryChanged = true;
        }
        // A position the server holds for a file that has none on the card.
        if (serverHasPositions && Storage.exists(sdPath.c_str()) && !readLocalPosition(sdPath).present &&
            serverPositions.find(file.path, foundLine)) {
          ServerPosition position;
          LOG_INF("LSYNC", "Position: none on the card, restoring the server's");
          if (parsePositionLine(foundLine, position) && writeServerPositionAsLocal(sdPath, position)) {
            known.spine = position.spine;
            known.page = position.page;
            known.total = position.total;
            changed = true;
            outcome.positionsRestored++;
          }
        }
        if (changed) {
          if (!journalOpen) journalOpen = Storage.openFileForWrite("LSYNC", journalPathOf(book.id), journal);
          if (!journalOpen || !writeLine(journal, recordLineOf(known))) {
            // The card does not take writes: stop here rather than keep working on it.
            outcome.error = "write " + journalPathOf(book.id);
            bookComplete = false;
            break;
          }
          journal.flush();
        }
      }
      if (journalOpen) journal.close();
    }
    if (!foldJournalIntoRecord(book.id) && outcome.error.empty()) outcome.error = "write " + fetchedListPathOf(book.id);
    if (!outcome.error.empty()) return finish();

    if (!bookComplete) {
      booksComplete = false;
      break;
    }
    store.setVersionOfBook(book.id, book.version);
    store.saveToFile();
  }
  if (!booksComplete) return finish();
  if (shelfChanged) store.shelfVersion = status.shelfVersion;
  currentTitle.clear();
  currentNumber = 0;
  currentCount = 0;

  // ---- Sleep images: when the server's set changed, and also when an image fetched earlier is no
  // longer anywhere on the card, so that it comes back.
  bool fetchedWallpaperMissing = false;
  for (const auto& file : loadFetchedWallpapers()) {
    if (findWallpaperOnCard(file.name).empty()) fetchedWallpaperMissing = true;
  }
  // Also when the layout of the images was changed here, so that the server gets it.
  const wallpaper_layout::State layout = wallpaper_layout::load();
  const bool layoutChangedHere = layout.changedAt != layout.agreedAt;
  if (status.wallpapersVersion != store.wallpapersVersion || fetchedWallpaperMissing || layoutChangedHere) {
    std::vector<WantedFile> wanted;
    // The time of the last change of the server's layout; it comes with the list.
    int64_t serverLayoutChangedAt = 0;
    std::string serverLayoutText;
    if (status.wallpapersVersion != "-") {
      String text;
      if (!impl_->getText("wallpapers/", MAX_LIST_BYTES, text, outcome.error)) return finish();
      forEachLine(std::string_view(text.c_str(), text.length()), [&](const std::string_view line) {
        if (line.rfind("LT ", 0) == 0) serverLayoutChangedAt = std::strtoll(std::string(line.substr(3)).c_str(), nullptr, 10);
        // The lines of the layout all begin with L and a second letter.
        if (line.size() > 2 && line[0] == 'L' && line[2] == ' ') serverLayoutText.append(line).append("\n");
        std::string_view fields[4];
        if (line.rfind("W ", 0) != 0 || !splitFields(line, fields, 4)) return;
        wanted.push_back(WantedFile{std::string(fields[3]), std::string(fields[2]), toUnsigned(fields[1])});
      });
    }
    std::vector<WallpaperFile> files = loadFetchedWallpapers();
    for (size_t i = 0; i < wanted.size(); ++i) {
      const WantedFile& file = wanted[i];
      const auto known = std::find_if(files.begin(), files.end(),
                                      [&file](const WallpaperFile& w) { return w.name == file.path; });
      std::string sdPath = findWallpaperOnCard(file.path);
      if (known != files.end() && known->version == file.version && !sdPath.empty()) continue;
      if (isStopRequested(Step::FetchingWallpapers, static_cast<int>(i), static_cast<int>(wanted.size()),
                          file.path.c_str())) {
        return finish();
      }
      if (sdPath.empty()) sdPath = std::string(WALLPAPER_DIR) + "/" + file.path;
      const auto isCancelRequestedDuringFile = [&]() {
        return isStopRequested(Step::FetchingWallpapers, static_cast<int>(i), static_cast<int>(wanted.size()),
                               file.path.c_str());
      };
      if (!impl_->fetchToFile("wallpaper/" + encodedPath(file.path), sdPath, file.size, file.version,
                              isCancelRequestedDuringFile, outcome.error)) {
        if (outcome.cancelled) outcome.error.clear();
        return finish();
      }
      sleepImageChanged(sdPath.c_str());
      if (known == files.end()) {
        files.push_back(WallpaperFile{file.path, file.version});
      } else {
        known->version = file.version;
      }
      saveFetchedWallpapers(files);
      outcome.wallpapersFetched++;
    }
    // Images fetched earlier that the server no longer has.
    for (auto file = files.begin(); file != files.end();) {
      const bool listed = std::any_of(wanted.begin(), wanted.end(),
                                      [&file](const WantedFile& w) { return w.path == file->name; });
      if (listed) {
        ++file;
        continue;
      }
      const std::string sdPath = findWallpaperOnCard(file->name);
      if (!sdPath.empty() && Storage.remove(sdPath.c_str())) sleepImageChanged(sdPath.c_str());
      file = files.erase(file);
      outcome.wallpapersDeleted++;
    }
    // The record keeps the server's order; that is the order the images are browsed in.
    std::vector<WallpaperFile> inServerOrder;
    inServerOrder.reserve(files.size());
    for (const auto& wantedFile : wanted) {
      const auto known = std::find_if(files.begin(), files.end(),
                                      [&wantedFile](const WallpaperFile& w) { return w.name == wantedFile.path; });
      if (known != files.end()) inServerOrder.push_back(*known);
    }
    saveFetchedWallpapers(inServerOrder);
    std::string agreedWallpapersVersion = status.wallpapersVersion;
    // The layout changed here later than the server's: the server takes this one.
    if (layoutChangedHere && status.wallpapersVersion != "-" && layout.changedAt > serverLayoutChangedAt) {
      int64_t keptChangedAt = 0;
      if (!impl_->postWallpaperLayout(wallpaper_layout::text(layout.changedAt), agreedWallpapersVersion, keptChangedAt,
                                      outcome.error)) {
        return finish();
      }
      wallpaper_layout::markChangedAndAgreedAt(keptChangedAt);
      LOG_INF("LSYNC", "Wallpaper layout handed in: changed at %lld, server had %lld",
              static_cast<long long>(layout.changedAt), static_cast<long long>(serverLayoutChangedAt));
    } else if (status.wallpapersVersion != "-" && (layoutChangedHere || serverLayoutChangedAt != layout.agreedAt)) {
      // The server's layout is the later one, or the only one that changed: it becomes the layout here.
      std::vector<std::string> imageNames;
      imageNames.reserve(wanted.size());
      for (const auto& wantedFile : wanted) imageNames.push_back(wantedFile.path);
      storeServerWallpaperLayoutAndMoveImagesToTheirPlaces(serverLayoutText, imageNames, serverLayoutChangedAt);
      LOG_INF("LSYNC", "Wallpaper layout taken from the server: changed at %lld, here it was %lld",
              static_cast<long long>(serverLayoutChangedAt), static_cast<long long>(layout.changedAt));
    }
    store.wallpapersVersion = agreedWallpapersVersion;
  }

  // ---- Font supplements: small font files holding the characters the books use and the reading
  // fonts on the card lack. Asked about when the server's set changed, or when the families on the
  // card are not the ones asked about last time. One family is dealt with at a time and the record
  // is written to the card as it goes, so that what is held in memory is one family's few files
  // however many families the card has.
  const auto fontFamilies = fontFamilyDirsOnCard();
  std::string familiesText;
  for (const auto& family : fontFamilies) {
    if (!familiesText.empty()) familiesText += ',';
    familiesText += family.first;
  }
  std::string recordedVersion;
  std::string recordedFamilies;
  readFontSupplementRecordHeader(recordedVersion, recordedFamilies);
  if (!familiesText.empty() && (status.fontSupplementsVersion != recordedVersion || familiesText != recordedFamilies)) {
    // A file's path on the server is "<family>/<file name>"; on the card it lies in that family's folder.
    const auto sdPathOfSupplement = [&fontFamilies](const std::string& path) {
      const size_t slash = path.find('/');
      const std::string family = path.substr(0, slash);
      for (const auto& known : fontFamilies) {
        if (known.first == family) return known.second + path.substr(slash);
      }
      return std::string();
    };
    Storage.remove(NEW_FONT_SUPPLEMENTS_PATH);
    appendLineToFile(NEW_FONT_SUPPLEMENTS_PATH, "V " + status.fontSupplementsVersion + " " + familiesText);
    int fetchedCount = 0;
    int listedCount = 0;
    for (size_t familyIndex = 0; familyIndex < fontFamilies.size(); ++familyIndex) {
      std::vector<WantedFile> wanted;
      if (status.fontSupplementsVersion != "-") {
        String text;
        if (!impl_->getText("font_supplements/?families=" + fontFamilies[familyIndex].first, MAX_LIST_BYTES, text,
                            outcome.error)) {
          return finish();
        }
        forEachLine(std::string_view(text.c_str(), text.length()), [&wanted](const std::string_view line) {
          std::string_view fields[4];
          if (line.rfind("Y ", 0) != 0 || !splitFields(line, fields, 4)) return;
          wanted.push_back(WantedFile{std::string(fields[3]), std::string(fields[2]), toUnsigned(fields[1])});
        });
      }
      for (const WantedFile& file : wanted) {
        const std::string sdPath = sdPathOfSupplement(file.path);
        if (sdPath.empty()) continue;
        listedCount++;
        const bool current = Storage.exists(sdPath.c_str()) &&
                             recordedFontSupplementVersion(FETCHED_FONT_SUPPLEMENTS_PATH, file.path) == file.version;
        if (!current) {
          const auto isCancelRequestedDuringFile = [&]() {
            return isStopRequested(Step::FetchingFontSupplements, static_cast<int>(familyIndex),
                                   static_cast<int>(fontFamilies.size()), file.path.c_str());
          };
          if (isCancelRequestedDuringFile()) return finish();
          if (!impl_->fetchToFile("font_supplement/" + file.path, sdPath, file.size, file.version,
                                  isCancelRequestedDuringFile, outcome.error)) {
            if (outcome.cancelled) outcome.error.clear();
            return finish();
          }
          fetchedCount++;
        }
        appendLineToFile(NEW_FONT_SUPPLEMENTS_PATH, "Y " + file.version + " " + file.path);
      }
    }
    // Supplements the record held before that are not in the new one: the server no longer lists them.
    {
      LineReader recordBefore;
      std::string line;
      if (recordBefore.open(FETCHED_FONT_SUPPLEMENTS_PATH)) {
        while (recordBefore.readNextLine(line)) {
          std::string_view fields[3];
          if (!splitFields(line, fields, 3) || fields[0] != "Y") continue;
          const std::string path(fields[2]);
          if (!recordedFontSupplementVersion(NEW_FONT_SUPPLEMENTS_PATH, path).empty()) continue;
          const std::string sdPath = sdPathOfSupplement(path);
          if (!sdPath.empty()) Storage.remove(sdPath.c_str());
        }
      }
    }
    Storage.replaceFile(NEW_FONT_SUPPLEMENTS_PATH, FETCHED_FONT_SUPPLEMENTS_PATH);
    LOG_INF("LSYNC", "Font supplements: version %s, %d of %d fetched", status.fontSupplementsVersion.c_str(),
            fetchedCount, listedCount);
  }

  store.positionsVersion = positionsElsewhereVersion;
  store.lastSyncAt = localTimeText();
  return finish();
}

int fetchedWallpaperRankOf(const std::string& name) {
  LineReader record;
  if (!record.open(FETCHED_WALLPAPERS_PATH)) return -1;
  std::string line;
  int rank = 0;
  while (record.readNextLine(line)) {
    std::string_view fields[3];
    if (line.rfind("W ", 0) != 0 || !splitFields(line, fields, 3)) continue;
    if (fields[2] == name) return rank;
    rank++;
  }
  return -1;
}

void forgetFetchedWallpaper(const std::string& name) {
  std::vector<WallpaperFile> files = loadFetchedWallpapers();
  const auto known =
      std::find_if(files.begin(), files.end(), [&name](const WallpaperFile& w) { return w.name == name; });
  if (known == files.end()) return;
  files.erase(known);
  saveFetchedWallpapers(files);
}

}  // namespace library_sync
