#pragma once

#include <HalStorage.h>
#include <PersistableStore.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

// Records of one fixed size in a file on the card, each beginning with a 32-bit id, kept in the
// order of the ids with one record an id. A record is found by halving the file, so the memory used
// does not depend on how many there are. The file is opened at the first use and stays open until
// close().
class IdRecordFile {
 public:
  static constexpr size_t MAX_RECORD_BYTES = 8;

  // `recordSize` is at least 4 and at most MAX_RECORD_BYTES.
  IdRecordFile(std::string path, size_t recordSize);
  ~IdRecordFile();
  IdRecordFile(const IdRecordFile&) = delete;
  IdRecordFile& operator=(const IdRecordFile&) = delete;

  // 0 when the card could not be read.
  uint32_t count();
  // Copies the record of `id` to `record`. False when there is none or the card could not be read.
  bool find(uint32_t id, void* record);
  bool contains(uint32_t id);
  // Copies the record at `index`, which is below count(). False when the card could not be read.
  bool readAt(uint32_t index, void* record);
  // Takes a copy of `record` in place of the one with its id, or as a new one. False when the card
  // could not be written.
  bool put(const void* record);
  // False when the card could not be written; true when there was no such record.
  bool removeRecordOf(uint32_t id);
  // Has what was put and removed written to the card. False when that failed.
  bool sync();
  void close();
  void closeAndRemoveFile();

 private:
  bool open();
  bool findPlaceOf(uint32_t id, uint32_t& index, bool& found);

  const std::string path;
  const size_t recordSize;
  HalFile file;
  uint32_t recordCount = 0;
};

// Settings and progress markers of the library updater: where the server is,
// which versions of the shelf, of each book and of the wallpaper set the
// last sync brought the device up to, and the settings the server hands over.
class LibrarySyncStore : public PersistableStore<LibrarySyncStore> {
  LibrarySyncStore() = default;
  friend class PersistableStore<LibrarySyncStore>;

 public:
  static const char* getFilePath() { return "/.crosspoint/library_sync.json"; }
  void toJson(JsonDocument& doc) const;
  bool fromJson(JsonVariantConst doc);

  // Moves the address out of a settings file dropped at the SD root (the place
  // a computer can write to) into this store, and removes that file. Returns
  // true when an address was taken over.
  bool importAddressFromSdRootAndSave();

  // The (book id, version) of every book whose files are complete on the device are in a file on the
  // card, in the order of the ids; none of them is held in memory.
  // 0 for a book that is not known.
  uint32_t versionOfBook(uint32_t bookId);
  // False for a book that is not known.
  bool findVersionOfBook(uint32_t bookId, uint32_t& version);
  void setVersionOfBook(uint32_t bookId, uint32_t version);
  void forgetBook(uint32_t bookId);
  void forgetAllBooks();
  uint32_t bookCount();
  // The book at `index`, which is below bookCount(). False when the card could not be read.
  bool readBookAt(uint32_t index, uint32_t& bookId, uint32_t& version);
  // Closes the file of the books; the next use opens it again.
  void closeBookVersions();

  // Base address of the device interface, ending in "/".
  std::string url;
  // Optional second address of the same server, tried first: one that reaches it without going
  // through the relay behind `url`. Empty when there is none.
  std::string directUrl;
  // Local time the last complete sync finished, as shown to the user.
  std::string lastSyncAt;
  std::string shelfVersion;
  std::string wallpapersVersion;
  // Invoice carrier code as set on the server; empty when none is set.
  std::string invoiceCarrier;
  // Version of the reading positions reported by other devices that the last complete sync took over.
  std::string positionsVersion;

 private:
  IdRecordFile bookVersions{"/.crosspoint/library_sync/book_versions.bin", 2 * sizeof(uint32_t)};
};

#define LIBRARY_SYNC LibrarySyncStore::getInstance()
