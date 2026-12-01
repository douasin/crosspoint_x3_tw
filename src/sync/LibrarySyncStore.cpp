#include "LibrarySyncStore.h"

#include <HalStorage.h>
#include <Logging.h>

#include <algorithm>

namespace {
constexpr char SD_ROOT_SETTINGS_PATH[] = "/library_sync.json";
}

void LibrarySyncStore::toJson(JsonDocument& doc) const {
  doc["url"] = url;
  doc["directUrl"] = directUrl;
  doc["lastSyncAt"] = lastSyncAt;
  doc["shelfVersion"] = shelfVersion;
  doc["wallpapersVersion"] = wallpapersVersion;
  doc["invoiceCarrier"] = invoiceCarrier;
  doc["positionsVersion"] = positionsVersion;
  JsonArray books = doc["books"].to<JsonArray>();
  for (const auto& [bookId, version] : bookVersions) {
    JsonArray pair = books.add<JsonArray>();
    pair.add(bookId);
    pair.add(version);
  }
}

bool LibrarySyncStore::fromJson(JsonVariantConst doc) {
  url = doc["url"] | "";
  directUrl = doc["directUrl"] | "";
  lastSyncAt = doc["lastSyncAt"] | "";
  shelfVersion = doc["shelfVersion"] | "";
  wallpapersVersion = doc["wallpapersVersion"] | "";
  invoiceCarrier = doc["invoiceCarrier"] | "";
  positionsVersion = doc["positionsVersion"] | "";
  bookVersions.clear();
  for (JsonVariantConst pair : doc["books"].as<JsonArrayConst>()) {
    bookVersions.emplace_back(pair[0] | 0U, pair[1] | 0U);
  }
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
    bookVersions.clear();
  }
  if (!saveToFile()) return false;
  Storage.remove(SD_ROOT_SETTINGS_PATH);
  return true;
}

uint32_t LibrarySyncStore::versionOfBook(const uint32_t bookId) const {
  const auto found = std::find_if(bookVersions.begin(), bookVersions.end(),
                                  [bookId](const auto& entry) { return entry.first == bookId; });
  return found == bookVersions.end() ? 0 : found->second;
}

void LibrarySyncStore::setVersionOfBook(const uint32_t bookId, const uint32_t version) {
  const auto found = std::find_if(bookVersions.begin(), bookVersions.end(),
                                  [bookId](const auto& entry) { return entry.first == bookId; });
  if (found == bookVersions.end()) {
    bookVersions.emplace_back(bookId, version);
  } else {
    found->second = version;
  }
}

void LibrarySyncStore::forgetBook(const uint32_t bookId) {
  bookVersions.erase(std::remove_if(bookVersions.begin(), bookVersions.end(),
                                    [bookId](const auto& entry) { return entry.first == bookId; }),
                     bookVersions.end());
}
