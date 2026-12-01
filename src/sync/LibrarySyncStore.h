#pragma once

#include <PersistableStore.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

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

  uint32_t versionOfBook(uint32_t bookId) const;
  void setVersionOfBook(uint32_t bookId, uint32_t version);
  void forgetBook(uint32_t bookId);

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
  // (book id, version) of every book whose files are complete on the device.
  std::vector<std::pair<uint32_t, uint32_t>> bookVersions;
};

#define LIBRARY_SYNC LibrarySyncStore::getInstance()
