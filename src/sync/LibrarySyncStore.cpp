#include "LibrarySyncStore.h"

#include <HalStorage.h>
#include <Logging.h>

#include <algorithm>
#include <cstring>

namespace {
constexpr char SD_ROOT_SETTINGS_PATH[] = "/library_sync.json";
// How many records are moved at a time when a record is put between others or taken out.
constexpr uint32_t RECORDS_PER_MOVE = 64;

struct BookVersion {
  uint32_t bookId;
  uint32_t version;
};
}  // namespace

IdRecordFile::IdRecordFile(std::string path, const size_t recordSize) : path(std::move(path)), recordSize(recordSize) {}

IdRecordFile::~IdRecordFile() { close(); }

bool IdRecordFile::open() {
  if (file) return true;
  const size_t slash = path.find_last_of('/');
  if (slash != std::string::npos && slash > 0) Storage.mkdir(path.substr(0, slash).c_str());
  file = Storage.open(path.c_str(), O_RDWR | O_CREAT);
  if (!file) return false;
  recordCount = static_cast<uint32_t>(file.fileSize() / recordSize);
  return true;
}

void IdRecordFile::close() {
  if (file) file.close();
}

void IdRecordFile::closeAndRemoveFile() {
  close();
  if (Storage.exists(path.c_str())) Storage.remove(path.c_str());
}

bool IdRecordFile::sync() { return !file || file.sync(); }

uint32_t IdRecordFile::count() { return open() ? recordCount : 0; }

bool IdRecordFile::readAt(const uint32_t index, void* record) {
  return open() && file.seek(index * recordSize) && file.read(record, recordSize) == static_cast<int>(recordSize);
}

// `index` gets where the record of `id` is, or where it would go; `found` says which.
bool IdRecordFile::findPlaceOf(const uint32_t id, uint32_t& index, bool& found) {
  if (!open()) return false;
  uint32_t low = 0;
  uint32_t high = recordCount;
  uint32_t idThere = 0;
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    if (!file.seek(middle * recordSize) || file.read(&idThere, sizeof(idThere)) != static_cast<int>(sizeof(idThere))) {
      return false;
    }
    if (idThere == id) {
      index = middle;
      found = true;
      return true;
    }
    if (idThere < id) {
      low = middle + 1;
    } else {
      high = middle;
    }
  }
  index = low;
  found = false;
  return true;
}

bool IdRecordFile::find(const uint32_t id, void* record) {
  uint32_t index = 0;
  bool found = false;
  return findPlaceOf(id, index, found) && found && readAt(index, record);
}

bool IdRecordFile::contains(const uint32_t id) {
  uint32_t index = 0;
  bool found = false;
  return findPlaceOf(id, index, found) && found;
}

bool IdRecordFile::put(const void* record) {
  uint32_t id = 0;
  memcpy(&id, record, sizeof(id));
  uint32_t index = 0;
  bool found = false;
  if (!findPlaceOf(id, index, found)) return false;
  if (!found) {
    // The records from `index` on each move one place up, the last ones first.
    uint8_t moved[RECORDS_PER_MOVE * MAX_RECORD_BYTES];
    for (uint32_t end = recordCount; end > index;) {
      const uint32_t movedCount = std::min(RECORDS_PER_MOVE, end - index);
      const uint32_t first = end - movedCount;
      const size_t byteCount = movedCount * recordSize;
      if (!file.seek(first * recordSize) || file.read(moved, byteCount) != static_cast<int>(byteCount) ||
          !file.seek((first + 1) * recordSize) || file.write(moved, byteCount) != byteCount) {
        return false;
      }
      end = first;
    }
    recordCount++;
  }
  return file.seek(index * recordSize) && file.write(record, recordSize) == recordSize;
}

bool IdRecordFile::removeRecordOf(const uint32_t id) {
  uint32_t index = 0;
  bool found = false;
  if (!findPlaceOf(id, index, found)) return false;
  if (!found) return true;
  // The records after `index` each move one place down, the first ones first.
  uint8_t moved[RECORDS_PER_MOVE * MAX_RECORD_BYTES];
  for (uint32_t first = index + 1; first < recordCount;) {
    const uint32_t movedCount = std::min(RECORDS_PER_MOVE, recordCount - first);
    const size_t byteCount = movedCount * recordSize;
    if (!file.seek(first * recordSize) || file.read(moved, byteCount) != static_cast<int>(byteCount) ||
        !file.seek((first - 1) * recordSize) || file.write(moved, byteCount) != byteCount) {
      return false;
    }
    first += movedCount;
  }
  recordCount--;
  return file.truncate(static_cast<uint64_t>(recordCount) * recordSize);
}

void LibrarySyncStore::toJson(JsonDocument& doc) const {
  doc["url"] = url;
  doc["directUrl"] = directUrl;
  doc["lastSyncAt"] = lastSyncAt;
  doc["shelfVersion"] = shelfVersion;
  doc["wallpapersVersion"] = wallpapersVersion;
  doc["invoiceCarrier"] = invoiceCarrier;
  doc["positionsVersion"] = positionsVersion;
}

bool LibrarySyncStore::fromJson(JsonVariantConst doc) {
  url = doc["url"] | "";
  directUrl = doc["directUrl"] | "";
  lastSyncAt = doc["lastSyncAt"] | "";
  shelfVersion = doc["shelfVersion"] | "";
  wallpapersVersion = doc["wallpapersVersion"] | "";
  invoiceCarrier = doc["invoiceCarrier"] | "";
  positionsVersion = doc["positionsVersion"] | "";
  // A file written before the books had a file of their own lists them here: they go to that file,
  // once, and the next save leaves them out of this one.
  const JsonArrayConst booksOfOldFile = doc["books"].as<JsonArrayConst>();
  if (booksOfOldFile.size() > 0 && bookVersions.count() == 0) {
    for (JsonVariantConst pair : booksOfOldFile) {
      const BookVersion record{pair[0] | 0U, pair[1] | 0U};
      bookVersions.put(&record);
    }
    bookVersions.sync();
  }
  bookVersions.close();
  return true;
}

bool LibrarySyncStore::importAddressFromSdRootAndSave() {
  if (!Storage.exists(SD_ROOT_SETTINGS_PATH)) return false;
  JsonDocument doc;
  std::string address;
  if (readDocFromFile(SD_ROOT_SETTINGS_PATH, doc)) address = doc["url"] | "";
  if (address.empty()) {
    LOG_ERR("LSYNC", "%s has no url; left in place", SD_ROOT_SETTINGS_PATH);
    return false;
  }
  if (address.back() != '/') address += '/';
  directUrl = doc["directUrl"] | "";
  if (!directUrl.empty() && directUrl.back() != '/') directUrl += '/';
  if (address != url) {
    // A different server: what was synced from the previous one says nothing about this one.
    url = address;
    shelfVersion.clear();
    wallpapersVersion.clear();
    positionsVersion.clear();
    forgetAllBooks();
  }
  if (!saveToFile()) return false;
  Storage.remove(SD_ROOT_SETTINGS_PATH);
  return true;
}

uint32_t LibrarySyncStore::versionOfBook(const uint32_t bookId) {
  uint32_t version = 0;
  return findVersionOfBook(bookId, version) ? version : 0;
}

bool LibrarySyncStore::findVersionOfBook(const uint32_t bookId, uint32_t& version) {
  BookVersion record{};
  if (!bookVersions.find(bookId, &record)) return false;
  version = record.version;
  return true;
}

void LibrarySyncStore::setVersionOfBook(const uint32_t bookId, const uint32_t version) {
  const BookVersion record{bookId, version};
  if (!bookVersions.put(&record) || !bookVersions.sync()) {
    LOG_ERR("LSYNC", "Could not write the version of book %lu", static_cast<unsigned long>(bookId));
  }
}

void LibrarySyncStore::forgetBook(const uint32_t bookId) {
  if (!bookVersions.removeRecordOf(bookId) || !bookVersions.sync()) {
    LOG_ERR("LSYNC", "Could not forget book %lu", static_cast<unsigned long>(bookId));
  }
}

void LibrarySyncStore::forgetAllBooks() { bookVersions.closeAndRemoveFile(); }

uint32_t LibrarySyncStore::bookCount() { return bookVersions.count(); }

bool LibrarySyncStore::readBookAt(const uint32_t index, uint32_t& bookId, uint32_t& version) {
  BookVersion record{};
  if (!bookVersions.readAt(index, &record)) return false;
  bookId = record.bookId;
  version = record.version;
  return true;
}

void LibrarySyncStore::closeBookVersions() { bookVersions.close(); }
