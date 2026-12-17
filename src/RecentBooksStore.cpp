#include "RecentBooksStore.h"

#include <ArduinoJson.h>
#include <HalStorage.h>
#include <Logging.h>
#include <PersistableStore.h>

#include <algorithm>
#include <string_view>

#include "sync/LineListFile.h"
#include "util/ReadingDisplay.h"

namespace {
// A line a book: path, title, author and cover path, each ended by FIELD_END but the last.
constexpr char LIST_PATH[] = "/.crosspoint/recent_books.txt";
constexpr char LIST_BEING_WRITTEN_PATH[] = "/.crosspoint/recent_books.txt.new";
constexpr char FIELD_END = '\t';
// The list an earlier version kept, of at most EARLIER_LIST_BOOKS files.
constexpr char EARLIER_LIST_PATH[] = "/.crosspoint/recent.json";
constexpr size_t EARLIER_LIST_BOOKS = 10;

void appendField(std::string& line, const std::string& field) {
  for (const char c : field) line += (c == FIELD_END || c == '\n' || c == '\r') ? ' ' : c;
}

std::string lineOf(const std::string& path, const std::string& title, const std::string& author,
                   const std::string& coverBmpPath) {
  std::string line;
  line.reserve(path.size() + title.size() + author.size() + coverBmpPath.size() + 3);
  appendField(line, path);
  line += FIELD_END;
  appendField(line, title);
  line += FIELD_END;
  appendField(line, author);
  line += FIELD_END;
  appendField(line, coverBmpPath);
  return line;
}

std::string_view pathOfLine(const std::string_view line) { return line.substr(0, line.find(FIELD_END)); }

// Takes the next field off the front of `rest`.
std::string takeField(std::string_view& rest) {
  const size_t end = rest.find(FIELD_END);
  const std::string field(rest.substr(0, end));
  rest = end == std::string_view::npos ? std::string_view() : rest.substr(end + 1);
  return field;
}

void bookOfLine(const std::string& line, RecentBook& out) {
  std::string_view rest(line);
  out.path = takeField(rest);
  out.title = takeField(rest);
  out.author = takeField(rest);
  out.coverBmpPath = takeField(rest);
  out.place.clear();
}

// What the files of one book have in common: the folder, with the slash that ends it, where the
// folder is one book; the file's own path otherwise.
std::string bookKeyOf(const std::string& path) {
  if (reading_display::kindOfBookAt(path) == reading_display::Kind::None) return path;
  return path.substr(0, path.find_last_of('/') + 1);
}

bool isPathOfBook(const std::string_view path, const std::string& bookKey) {
  if (bookKey.back() != '/') return path == bookKey;
  return path.size() > bookKey.size() && path.compare(0, bookKey.size(), bookKey) == 0 &&
         path.find('/', bookKey.size()) == std::string_view::npos;
}

bool writeLine(HalFile& file, const std::string& line) {
  return file.write(line.data(), line.size()) == line.size() && file.write("\n", 1) == 1;
}

// Writes the list anew: `firstLine` unless it is empty, then every line of the list that `keepLine`
// returns true for, as `keepLine` leaves it. Returns how many lines were written, or -1 when the
// card could not be written; the list is then as it was.
template <typename KeepLine>
int writeListAnew(const std::string& firstLine, KeepLine keepLine) {
  HalFile listBeingWritten;
  if (!Storage.openFileForWrite("RBS", LIST_BEING_WRITTEN_PATH, listBeingWritten)) return -1;
  int linesWritten = 0;
  bool written = true;
  if (!firstLine.empty()) {
    written = writeLine(listBeingWritten, firstLine);
    linesWritten++;
  }
  LineReader reader;
  std::string line;
  if (reader.open(LIST_PATH)) {
    while (written && reader.readNextLine(line)) {
      if (!keepLine(line)) continue;
      written = writeLine(listBeingWritten, line);
      linesWritten++;
    }
    reader.close();
  }
  written = written && listBeingWritten.sync();
  if (!listBeingWritten.close() || !written) {
    Storage.remove(LIST_BEING_WRITTEN_PATH);
    return -1;
  }
  return Storage.replaceFile(LIST_BEING_WRITTEN_PATH, LIST_PATH) ? linesWritten : -1;
}

bool hasLineOfPath(const std::string& path) {
  LineReader reader;
  std::string line;
  if (!reader.open(LIST_PATH)) return false;
  while (reader.readNextLine(line)) {
    if (pathOfLine(line) == path) return true;
  }
  return false;
}
}  // namespace

void RecentBooksStore::takeCountOfListWrittenAnew(const int linesWritten) {
  if (linesWritten < 0) {
    LOG_ERR("RBS", "Failed to write the recent books");
    return;
  }
  count = linesWritten;
  rankReadLast = 0;
  offsetReadLast = 0;
}

// Of the earlier list's files, the first of each book, in the order they have there.
void RecentBooksStore::makeListFromEarlierList() {
  JsonDocument doc;
  if (!PersistableStoreBase::readDocFromFile(EARLIER_LIST_PATH, doc)) return;
  HalFile listBeingWritten;
  if (!Storage.openFileForWrite("RBS", LIST_BEING_WRITTEN_PATH, listBeingWritten)) return;
  std::string bookKeys[EARLIER_LIST_BOOKS];
  size_t bookCount = 0;
  bool written = true;
  for (JsonObjectConst book : doc["books"].as<JsonArrayConst>()) {
    if (bookCount == EARLIER_LIST_BOOKS || !written) break;
    const std::string path = book["path"] | "";
    if (path.empty()) continue;
    const bool listed = std::any_of(bookKeys, bookKeys + bookCount,
                                    [&](const std::string& bookKey) { return isPathOfBook(path, bookKey); });
    if (listed) continue;
    bookKeys[bookCount++] = bookKeyOf(path);
    written = writeLine(listBeingWritten, lineOf(path, book["title"] | "", book["author"] | "", book["coverBmpPath"] | ""));
  }
  written = written && listBeingWritten.sync();
  if (!listBeingWritten.close() || !written || !Storage.replaceFile(LIST_BEING_WRITTEN_PATH, LIST_PATH)) {
    LOG_ERR("RBS", "Failed to make the recent books from the earlier list");
    Storage.remove(LIST_BEING_WRITTEN_PATH);
    return;
  }
  Storage.remove(EARLIER_LIST_PATH);
}

void RecentBooksStore::makeListFromEarlierListWhenAbsentAndCountBooks() {
  std::lock_guard<std::mutex> lock(mutex);
  if (!Storage.exists(LIST_PATH) && Storage.exists(EARLIER_LIST_PATH)) makeListFromEarlierList();
  count = 0;
  rankReadLast = 0;
  offsetReadLast = 0;
  LineReader reader;
  std::string line;
  if (reader.open(LIST_PATH)) {
    while (reader.readNextLine(line)) count++;
  }
  LOG_DBG("RBS", "Recent books counted (%d entries)", count);
}

void RecentBooksStore::addBook(const std::string& path, const std::string& title, const std::string& author,
                               const std::string& coverBmpPath) {
  std::lock_guard<std::mutex> lock(mutex);
  const std::string newLine = lineOf(path, title, author, coverBmpPath);
  {
    // The book opened last is opened again more often than any other: the list then stays as it is.
    LineReader reader;
    std::string firstLine;
    if (reader.open(LIST_PATH) && reader.readNextLine(firstLine) && firstLine == newLine) return;
  }
  const std::string bookKey = bookKeyOf(path);
  listReader.close();
  takeCountOfListWrittenAnew(
      writeListAnew(newLine, [&](std::string& line) { return !isPathOfBook(pathOfLine(line), bookKey); }));
}

void RecentBooksStore::updateBook(const std::string& path, const std::string& title, const std::string& author,
                                  const std::string& coverBmpPath) {
  std::lock_guard<std::mutex> lock(mutex);
  if (!hasLineOfPath(path)) return;
  listReader.close();
  takeCountOfListWrittenAnew(writeListAnew("", [&](std::string& line) {
    if (pathOfLine(line) == path) line = lineOf(path, title, author, coverBmpPath);
    return true;
  }));
}

bool RecentBooksStore::removeByPath(const std::string& path) {
  std::lock_guard<std::mutex> lock(mutex);
  if (!hasLineOfPath(path)) return false;
  listReader.close();
  takeCountOfListWrittenAnew(writeListAnew("", [&](std::string& line) { return pathOfLine(line) != path; }));
  return true;
}

void RecentBooksStore::updatePath(const std::string& oldPath, const std::string& newPath,
                                  const std::string& oldCachePath, const std::string& newCachePath) {
  std::lock_guard<std::mutex> lock(mutex);
  if (!hasLineOfPath(oldPath)) return;
  listReader.close();
  takeCountOfListWrittenAnew(writeListAnew("", [&](std::string& line) {
    if (pathOfLine(line) != oldPath) return true;
    RecentBook book;
    bookOfLine(line, book);
    if (!oldCachePath.empty() && !book.coverBmpPath.empty() && book.coverBmpPath.rfind(oldCachePath, 0) == 0) {
      book.coverBmpPath = newCachePath + book.coverBmpPath.substr(oldCachePath.size());
    }
    line = lineOf(newPath, book.title, book.author, book.coverBmpPath);
    return true;
  }));
}

bool RecentBooksStore::isMissing(const RecentBook& book) { return !Storage.exists(book.path.c_str()); }

bool RecentBooksStore::pruneMissing() {
  std::lock_guard<std::mutex> lock(mutex);
  const auto isLineOfBookOnCard = [](const std::string& line) {
    return Storage.exists(std::string(pathOfLine(line)).c_str());
  };
  bool anyMissing = false;
  {
    LineReader reader;
    std::string line;
    if (!reader.open(LIST_PATH)) return false;
    while (!anyMissing && reader.readNextLine(line)) anyMissing = !isLineOfBookOnCard(line);
  }
  if (!anyMissing) return false;
  listReader.close();
  takeCountOfListWrittenAnew(writeListAnew("", isLineOfBookOnCard));
  return true;
}

bool RecentBooksStore::readBookAt(const int rank, RecentBook& out) {
  std::lock_guard<std::mutex> lock(mutex);
  if (rank < 0 || rank >= count) return false;
  if (!listReader.isOpen() && !listReader.open(LIST_PATH)) return false;
  if (rank < rankReadLast) {
    rankReadLast = 0;
    offsetReadLast = 0;
  }
  listReader.seekToLineAt(offsetReadLast);
  std::string line;
  for (int lineRank = rankReadLast; lineRank <= rank; ++lineRank) {
    const size_t lineOffset = listReader.offsetOfNextLine();
    if (!listReader.readNextLine(line)) {
      // Opened anew the next time, in case the card was taken out and put back.
      listReader.close();
      return false;
    }
    rankReadLast = lineRank;
    offsetReadLast = lineOffset;
  }
  bookOfLine(line, out);
  return true;
}
