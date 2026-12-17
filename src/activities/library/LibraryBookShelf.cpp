#include "LibraryBookShelf.h"

#include <FixedRecordCardSorter.h>
#include <LibraryBuilder.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <cstring>

#include "RecentBooksStore.h"
#include "util/ReadingDisplay.h"

namespace {
constexpr char SHELF_PATH[] = "/.crosspoint/library.shelf";
constexpr char SHELF_BEING_WRITTEN_PATH[] = "/.crosspoint/library.shelf.new";
constexpr char SHELF_RUNS_PATH[] = "/.crosspoint/library.shelf.runs";
constexpr uint16_t SHELF_FORMAT_VERSION = 1;
constexpr uint16_t NO_FOLDER = 0xFFFF;
// Folders are counted this many at a time, so the counting takes the same memory however many there are.
constexpr uint16_t FOLDERS_PER_PASS = 256;

struct ShelfHeader {
  char magic[4];
  uint16_t formatVersion;
  uint16_t entryCount;
  // Of the index file the entries were made from: a hash of its bytes, and its size.
  uint32_t indexFingerprint;
  uint32_t indexSize;
};
constexpr char SHELF_MAGIC[4] = {'S', 'H', 'L', 'F'};
static_assert(sizeof(ShelfHeader) == 16, "the shelf file's header is 16 bytes");
static_assert(sizeof(LibraryBookShelf::StoredEntry) == 32, "an entry in the shelf file is 32 bytes");

// "/a/b/c.epub" -> folder "/a/b", file "c.epub"; a file in the root has an empty folder.
void splitPath(const std::string& path, std::string& folder, std::string& file) {
  const size_t slash = path.find_last_of('/');
  if (slash == std::string::npos) {
    folder.clear();
    file = path;
    return;
  }
  folder = path.substr(0, slash);
  file = path.substr(slash + 1);
}

// What an entry is called. A folder with several files goes by the folder's name; anything else
// by its one file's name without the extension, except that the one file of a folder that is
// itself a book (it says how its places are named, see util/ReadingDisplay.h) goes by the
// folder's name too.
std::string entryNameOf(const std::string& filePath, const uint16_t fileCount) {
  std::string folder;
  std::string file;
  splitPath(filePath, folder, file);
  const bool namedAfterFolder =
      fileCount > 1 || (!folder.empty() && reading_display::kindOfBookAt(filePath) != reading_display::Kind::None);
  if (!namedAfterFolder) return LibraryBookShelf::withoutExtension(file);
  std::string parent;
  std::string folderName;
  splitPath(folder, parent, folderName);
  return folderName;
}

bool isStoredEntryBefore(const void* a, const void* b) {
  const auto& first = *static_cast<const LibraryBookShelf::StoredEntry*>(a);
  const auto& second = *static_cast<const LibraryBookShelf::StoredEntry*>(b);
  const int byName = memcmp(first.nameStart, second.nameStart, sizeof(first.nameStart));
  if (byName != 0) return byName < 0;
  if (first.folderId != second.folderId) return first.folderId < second.folderId;
  return first.fileOrdinal < second.fileOrdinal;
}

// Where the entries of the recently opened books are kept while they are sorted.
constexpr char RECENT_ENTRIES_PATH[] = "/.crosspoint/library.shelf.recent.sorted";
constexpr char RECENT_ENTRIES_RUNS_PATH[] = "/.crosspoint/library.shelf.recent.runs";
// As many books as the index looks up in one reading.
constexpr int RECENT_BOOKS_PER_PASS = static_cast<int>(library::LibraryIndexFile::MAX_IDENTITY_LOOKUPS);

// The entry holding a recently opened book: where it sits in the shelf file, and the book's place
// among the recently opened books.
struct RecentEntry {
  uint16_t filePosition;
  uint16_t rank;
};

bool isRecentEntryBeforeInShelfFile(const void* a, const void* b) {
  const auto& first = *static_cast<const RecentEntry*>(a);
  const auto& second = *static_cast<const RecentEntry*>(b);
  if (first.filePosition != second.filePosition) return first.filePosition < second.filePosition;
  return first.rank < second.rank;
}

bool isRecentEntryMoreRecent(const void* a, const void* b) {
  return static_cast<const RecentEntry*>(a)->rank < static_cast<const RecentEntry*>(b)->rank;
}

// A hash (FNV-1a) of every byte of the index file, and its size. False when it could not be read.
bool readIndexFingerprintAndSize(uint32_t& fingerprint, uint32_t& size) {
  HalFile indexFile;
  if (!Storage.openFileForRead("LIB", library::libraryIndexPath(), indexFile)) return false;
  size = static_cast<uint32_t>(indexFile.fileSize());
  uint32_t hash = 2166136261u;
  uint8_t block[512];
  uint32_t bytesHashed = 0;
  int bytesRead = 0;
  while ((bytesRead = indexFile.read(block, sizeof(block))) > 0) {
    for (int i = 0; i < bytesRead; i++) hash = (hash ^ block[i]) * 16777619u;
    bytesHashed += static_cast<uint32_t>(bytesRead);
  }
  indexFile.close();
  fingerprint = hash;
  return bytesRead == 0 && bytesHashed == size;
}
}  // namespace

std::string LibraryBookShelf::withoutExtension(const std::string& fileName) {
  const size_t dot = fileName.find_last_of('.');
  return dot == std::string::npos || dot == 0 ? fileName : fileName.substr(0, dot);
}

void LibraryBookShelf::writeShelfFileWhenIndexChangedAndFindRecentEntries(library::LibraryIndexFile& index) {
  closeFolder();
  if (shelfFile_.isOpen()) shelfFile_.close();
  index_ = &index;
  entryCount_ = 0;
  recentCount_ = 0;
  recentFilePositions_.clear();
  recentRanks_.clear();
  recentFilePositionsAscending_.clear();

  uint32_t indexFingerprint = 0;
  uint32_t indexSize = 0;
  if (!readIndexFingerprintAndSize(indexFingerprint, indexSize)) {
    LOG_ERR("LIB", "book shelf: cannot read the index file");
    return;
  }
  if (!isShelfFileOfIndex(indexFingerprint, indexSize)) {
    const unsigned long startedAt = millis();
    if (shelfFile_.isOpen()) shelfFile_.close();
    if (!writeShelfFile(indexFingerprint, indexSize) || !isShelfFileOfIndex(indexFingerprint, indexSize)) {
      LOG_ERR("LIB", "book shelf: cannot make the shelf file");
      if (shelfFile_.isOpen()) shelfFile_.close();
      entryCount_ = 0;
      return;
    }
    LOG_INF("LIB", "book shelf: shelf file made in %lu ms", millis() - startedAt);
  }
  findRecentEntries();
  LOG_DBG("LIB", "book shelf: %u entries from %u books, %u recent, heap %u free, %u largest block",
          static_cast<unsigned>(entryCount_), static_cast<unsigned>(index.bookCount()),
          static_cast<unsigned>(recentCount_), static_cast<unsigned>(ESP.getFreeHeap()),
          static_cast<unsigned>(ESP.getMaxAllocHeap()));
}

// Opens the shelf file and reads its header. True, with the file left open and entryCount_ set,
// when it was made from the index these belong to.
bool LibraryBookShelf::isShelfFileOfIndex(const uint32_t indexFingerprint, const uint32_t indexSize) {
  if (!Storage.exists(SHELF_PATH) || !Storage.openFileForRead("LIB", SHELF_PATH, shelfFile_)) return false;
  ShelfHeader header{};
  const bool belongs = shelfFile_.read(&header, sizeof(header)) == static_cast<int>(sizeof(header)) &&
                       memcmp(header.magic, SHELF_MAGIC, sizeof(SHELF_MAGIC)) == 0 &&
                       header.formatVersion == SHELF_FORMAT_VERSION && header.indexFingerprint == indexFingerprint &&
                       header.indexSize == indexSize &&
                       shelfFile_.fileSize() == sizeof(header) + static_cast<size_t>(header.entryCount) * sizeof(StoredEntry);
  if (!belongs) {
    shelfFile_.close();
    return false;
  }
  entryCount_ = header.entryCount;
  return true;
}

// One entry per folder that holds book files, and one per book file in the card's root. The
// index is read through once for every FOLDERS_PER_PASS folders, counting the files of those
// folders; the entries go to the card sorted by name.
bool LibraryBookShelf::writeShelfFile(const uint32_t indexFingerprint, const uint32_t indexSize) {
  library::LibraryIndexFile& index = *index_;
  const uint16_t bookCount = index.bookCount();
  const uint16_t folderCount = index.header().folderCount;
  FixedRecordCardSorter sorter(sizeof(StoredEntry), isStoredEntryBefore, SHELF_RUNS_PATH);
  auto fileCounts = makeUniqueNoThrow<uint16_t[]>(FOLDERS_PER_PASS);
  auto firstFiles = makeUniqueNoThrow<uint16_t[]>(FOLDERS_PER_PASS);
  if (!sorter.isReady() || !fileCounts || !firstFiles) {
    LOG_ERR("LIB", "book shelf: no memory to make the shelf file");
    return false;
  }

  std::string path;
  std::string folder;
  std::string file;
  const auto addEntry = [&](const uint16_t folderId, const uint16_t fileCount, const uint16_t fileOrdinal) {
    StoredEntry stored{};
    const std::string name = entryNameOf(path, fileCount);
    memcpy(stored.nameStart, name.data(), std::min(name.size(), sizeof(stored.nameStart)));
    stored.folderId = folderId;
    stored.fileCount = fileCount;
    stored.fileOrdinal = fileOrdinal;
    return sorter.addRecordAndWriteRunWhenFull(&stored);
  };

  uint16_t rootFolderId = NO_FOLDER;
  library::ClixRecord record{};
  for (uint32_t firstFolder = 0; firstFolder < folderCount; firstFolder += FOLDERS_PER_PASS) {
    memset(fileCounts.get(), 0, FOLDERS_PER_PASS * sizeof(uint16_t));
    for (uint16_t ordinal = 0; ordinal < bookCount; ++ordinal) {
      if (!index.readRecord(ordinal, record)) return false;
      if (record.folderId < firstFolder || record.folderId >= firstFolder + FOLDERS_PER_PASS) continue;
      const uint16_t slot = static_cast<uint16_t>(record.folderId - firstFolder);
      if (fileCounts[slot] == 0) firstFiles[slot] = ordinal;
      fileCounts[slot]++;
    }
    for (uint16_t slot = 0; slot < FOLDERS_PER_PASS; ++slot) {
      if (fileCounts[slot] == 0) continue;
      if (!index.readRecord(firstFiles[slot], record) || !index.readPath(record, path)) return false;
      splitPath(path, folder, file);
      // Files in the root never group: the root is not a book. They are added below, each on its own.
      if (folder.empty()) {
        rootFolderId = static_cast<uint16_t>(firstFolder + slot);
        continue;
      }
      if (!addEntry(static_cast<uint16_t>(firstFolder + slot), fileCounts[slot], firstFiles[slot])) return false;
    }
  }
  for (uint16_t ordinal = 0; ordinal < bookCount && rootFolderId != NO_FOLDER; ++ordinal) {
    if (!index.readRecord(ordinal, record)) return false;
    if (record.folderId != rootFolderId) continue;
    if (!index.readPath(record, path) || !addEntry(rootFolderId, 1, ordinal)) return false;
  }

  HalFile shelfBeingWritten;
  if (!Storage.openFileForWrite("LIB", SHELF_BEING_WRITTEN_PATH, shelfBeingWritten)) return false;
  ShelfHeader header{};
  memcpy(header.magic, SHELF_MAGIC, sizeof(SHELF_MAGIC));
  header.formatVersion = SHELF_FORMAT_VERSION;
  header.entryCount = static_cast<uint16_t>(sorter.recordCount());
  header.indexFingerprint = indexFingerprint;
  header.indexSize = indexSize;
  const bool written = shelfBeingWritten.write(&header, sizeof(header)) == sizeof(header) &&
                       sorter.writeSortedRecordsAndRemoveRunFile(shelfBeingWritten) && shelfBeingWritten.sync();
  if (!shelfBeingWritten.close() || !written) {
    Storage.remove(SHELF_BEING_WRITTEN_PATH);
    return false;
  }
  return Storage.replaceFile(SHELF_BEING_WRITTEN_PATH, SHELF_PATH);
}

// Finds, for each recently opened book that is in the index, the entry holding it. An entry
// holding several of them is listed once, at the place of the most recent.
void LibraryBookShelf::findRecentEntries() {
  if (!writeRecentEntryLists()) {
    LOG_ERR("LIB", "book shelf: cannot list the entries of the recent books");
    recentFilePositions_.clear();
    recentRanks_.clear();
    recentFilePositionsAscending_.clear();
  }
  Storage.remove(RECENT_ENTRIES_PATH);
  recentCount_ = static_cast<uint16_t>(recentFilePositions_.count());
}

// The recently opened books are taken RECENT_BOOKS_PER_PASS at a time. Their entries are sorted on
// the card twice: by place in the shelf file, to leave each entry once, and then by how recent.
bool LibraryBookShelf::writeRecentEntryLists() {
  recentFilePositions_.clear();
  recentRanks_.clear();
  recentFilePositionsAscending_.clear();
  const int recentBookCount = RECENT_BOOKS.getCount();
  if (recentBookCount == 0 || entryCount_ == 0) return true;

  HalFile recentEntries;
  {
    FixedRecordCardSorter sorter(sizeof(RecentEntry), isRecentEntryBeforeInShelfFile, RECENT_ENTRIES_RUNS_PATH);
    if (!sorter.isReady()) return false;
    for (int firstRank = 0; firstRank < recentBookCount; firstRank += RECENT_BOOKS_PER_PASS) {
      const size_t bookCount = static_cast<size_t>(std::min(RECENT_BOOKS_PER_PASS, recentBookCount - firstRank));
      if (!addEntriesOfRecentBooksToSorter(firstRank, bookCount, sorter)) return false;
    }
    if (!Storage.openFileForWrite("LIB", RECENT_ENTRIES_PATH, recentEntries)) return false;
    const bool written = sorter.writeSortedRecordsAndRemoveRunFile(recentEntries);
    if (!recentEntries.close() || !written) return false;
  }

  FixedRecordCardSorter sorter(sizeof(RecentEntry), isRecentEntryMoreRecent, RECENT_ENTRIES_RUNS_PATH);
  if (!sorter.isReady() || !Storage.openFileForRead("LIB", RECENT_ENTRIES_PATH, recentEntries)) return false;
  RecentEntry recentEntry{};
  uint16_t filePositionAddedLast = 0xFFFF;
  bool added = true;
  while (added && recentEntries.read(&recentEntry, sizeof(recentEntry)) == static_cast<int>(sizeof(recentEntry))) {
    if (recentEntry.filePosition == filePositionAddedLast) continue;
    filePositionAddedLast = recentEntry.filePosition;
    added = recentFilePositionsAscending_.append(recentEntry.filePosition) &&
            sorter.addRecordAndWriteRunWhenFull(&recentEntry);
  }
  recentEntries.close();
  if (!added || !recentFilePositionsAscending_.finishAppending()) return false;

  Storage.remove(RECENT_ENTRIES_PATH);
  if (!Storage.openFileForWrite("LIB", RECENT_ENTRIES_PATH, recentEntries)) return false;
  const bool written = sorter.writeSortedRecordsAndRemoveRunFile(recentEntries);
  if (!recentEntries.close() || !written || !Storage.openFileForRead("LIB", RECENT_ENTRIES_PATH, recentEntries)) {
    return false;
  }
  while (added && recentEntries.read(&recentEntry, sizeof(recentEntry)) == static_cast<int>(sizeof(recentEntry))) {
    added = recentFilePositions_.append(recentEntry.filePosition) && recentRanks_.append(recentEntry.rank);
  }
  recentEntries.close();
  return added && recentFilePositions_.finishAppending() && recentRanks_.finishAppending();
}

// Finds the entries of the `bookCount` recently opened books from `firstRank` on, and gives the
// sorter each that was found.
bool LibraryBookShelf::addEntriesOfRecentBooksToSorter(const int firstRank, const size_t bookCount,
                                                       FixedRecordCardSorter& sorter) {
  library::LibraryIndexFile& index = *index_;
  library::BookIdentity identities[RECENT_BOOKS_PER_PASS];
  uint16_t rows[RECENT_BOOKS_PER_PASS];
  RecentBook book;
  for (size_t i = 0; i < bookCount; ++i) {
    if (!RECENT_BOOKS.readBookAt(firstRank + static_cast<int>(i), book)) return false;
    // Size unknown: every record's path is compared.
    identities[i] = library::BookIdentity{library::clixPathHash(book.path.data(), book.path.size()), 0};
    rows[i] = 0xFFFF;
  }
  if (!index.recentRowsFor(identities, bookCount, rows)) return false;

  // The folder and the place in the index of each of those books.
  uint16_t folderIds[RECENT_BOOKS_PER_PASS];
  uint16_t ordinals[RECENT_BOOKS_PER_PASS];
  bool inIndex[RECENT_BOOKS_PER_PASS];
  uint16_t foundAt[RECENT_BOOKS_PER_PASS];
  for (size_t i = 0; i < bookCount; ++i) {
    library::ClixRecord record{};
    ordinals[i] = rows[i] == 0xFFFF ? 0xFFFF : index.ordinalForRow(library::SortOrder::RecentAsc, rows[i]);
    inIndex[i] = ordinals[i] != 0xFFFF && index.readRecord(ordinals[i], record);
    folderIds[i] = record.folderId;
    foundAt[i] = 0xFFFF;
  }

  StoredEntry stored{};
  for (uint16_t filePosition = 0; filePosition < entryCount_; ++filePosition) {
    if (!readStoredEntry(filePosition, stored)) return false;
    for (size_t i = 0; i < bookCount; ++i) {
      if (!inIndex[i] || foundAt[i] != 0xFFFF) continue;
      const bool holdsIt = stored.fileCount > 1 ? stored.folderId == folderIds[i] : stored.fileOrdinal == ordinals[i];
      if (holdsIt) foundAt[i] = filePosition;
    }
  }

  for (size_t i = 0; i < bookCount; ++i) {
    if (foundAt[i] == 0xFFFF) continue;
    const RecentEntry recentEntry{foundAt[i], static_cast<uint16_t>(firstRank + static_cast<int>(i))};
    if (!sorter.addRecordAndWriteRunWhenFull(&recentEntry)) return false;
  }
  return true;
}

bool LibraryBookShelf::readStoredEntry(const uint16_t filePosition, StoredEntry& out) {
  return shelfFile_.isOpen() &&
         shelfFile_.seekSet(sizeof(ShelfHeader) + static_cast<size_t>(filePosition) * sizeof(StoredEntry)) &&
         shelfFile_.read(&out, sizeof(out)) == static_cast<int>(sizeof(out));
}

// The rows show the recent entries first, then the rest in the shelf file's order, which is by name.
uint16_t LibraryBookShelf::filePositionOfRow(const int row) const {
  if (row < recentCount_) return recentFilePositions_.valueAt(static_cast<uint32_t>(row));
  // The row counts the entries that are not recent.
  return static_cast<uint16_t>(recentFilePositionsAscending_.missingNumberAt(static_cast<uint32_t>(row - recentCount_)));
}

LibraryBookShelf::Entry LibraryBookShelf::entryOf(const StoredEntry& stored) {
  Entry entry;
  library::ClixRecord record{};
  std::string path;
  if (!index_->readRecord(stored.fileOrdinal, record) || !index_->readPath(record, path)) return entry;
  entry.fileCount = stored.fileCount;
  entry.name = entryNameOf(path, stored.fileCount);
  if (stored.fileCount > 1) {
    std::string file;
    splitPath(path, entry.path, file);
  } else {
    entry.path = std::move(path);
  }
  return entry;
}

LibraryBookShelf::Entry LibraryBookShelf::entry(const int position) {
  StoredEntry stored{};
  if (position < 0 || position >= entryCount_ || !readStoredEntry(filePositionOfRow(position), stored)) return Entry{};
  Entry entry = entryOf(stored);
  if (position < recentCount_) {
    entry.recentRank = static_cast<uint16_t>(position);
    RecentBook book;
    if (RECENT_BOOKS.readBookAt(recentRanks_.valueAt(static_cast<uint32_t>(position)), book)) {
      std::string folder;
      std::string file;
      splitPath(book.path, folder, file);
      entry.recentFile = withoutExtension(file);
    }
  }
  return entry;
}

bool LibraryBookShelf::isFolder(const int position) {
  StoredEntry stored{};
  return position >= 0 && position < entryCount_ && readStoredEntry(filePositionOfRow(position), stored) &&
         stored.fileCount > 1;
}

void LibraryBookShelf::openFolder(library::LibraryIndexFile& index, const int position) {
  files_.clear();
  StoredEntry stored{};
  if (position < 0 || position >= entryCount_ || !readStoredEntry(filePositionOfRow(position), stored)) return;
  openFolderEntry_ = entry(position);
  openEntry_ = position;
  std::string name;
  const uint16_t total = index.bookCount();
  for (uint16_t ordinal = 0; ordinal < total; ++ordinal) {
    library::ClixRecord record{};
    if (!index.readRecord(ordinal, record) || record.folderId != stored.folderId) continue;
    if (index.readName(record, name)) files_.push_back(File{name});
  }
  std::sort(files_.begin(), files_.end(), [](const File& a, const File& b) { return a.name < b.name; });
}

void LibraryBookShelf::closeFolder() {
  openEntry_ = -1;
  openFolderEntry_ = Entry{};
  files_.clear();
  files_.shrink_to_fit();
}

std::string LibraryBookShelf::filePath(const int position) const {
  return openFolderEntry().path + "/" + file(position).name;
}

int LibraryBookShelf::recentFilePosition() const {
  const std::string& recentFile = openFolderEntry().recentFile;
  if (recentFile.empty()) return 0;
  for (int position = 0; position < fileCount(); ++position) {
    if (withoutExtension(file(position).name) == recentFile) return position;
  }
  return 0;
}
