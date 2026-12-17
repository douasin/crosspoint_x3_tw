#include "WallpaperImageList.h"

#include <Logging.h>

#include <algorithm>
#include <cstring>

namespace {
constexpr char NAMES_PATH[] = "/.crosspoint/wallpaper_images.names";
constexpr char RECORDS_PATH[] = "/.crosspoint/wallpaper_images.records";
constexpr char RECORD_RUNS_PATH[] = "/.crosspoint/wallpaper_images.records.runs";
constexpr char KEYS_PATH[] = "/.crosspoint/wallpaper_images.keys";
constexpr char KEY_RUNS_PATH[] = "/.crosspoint/wallpaper_images.keys.runs";

constexpr size_t NAME_PREFIX_BYTES = 28;
constexpr size_t MAX_NAME_BYTES = 256;
constexpr uint32_t RECORDS_PER_READ = 16;

// One image. The name is in the names file; its first bytes are here as well, so that most
// comparisons of two names need no read.
struct Record {
  uint32_t nameOffset;
  uint16_t nameLength;
  uint16_t serverRank;
  uint8_t placeOrder;
  uint8_t place;
  uint8_t slotIndex;
  uint8_t unused;
  char namePrefix[NAME_PREFIX_BYTES];
};

// The names file of the list being built, for isRecordBefore; and whether a read of it failed.
HalFile* namesFileOfBuild = nullptr;
bool nameReadFailed = false;

uint8_t placeOrderOf(const WallpaperImageList::Image& image) {
  switch (image.place) {
    case WallpaperImageList::Place::RotationHidden:
      return 0;
    case WallpaperImageList::Place::Rotation:
      return 1;
    case WallpaperImageList::Place::Slot:
      return static_cast<uint8_t>(2 + image.slotIndex);
    default:
      return 0xFF;
  }
}

// Reads the whole name of `record` into `name`, which holds MAX_NAME_BYTES.
bool readNameOf(HalFile& names, const Record& record, char* name) {
  return names.seek(record.nameOffset) && names.read(name, record.nameLength) == static_cast<int>(record.nameLength);
}

bool isRecordBefore(const void* a, const void* b) {
  const auto* first = static_cast<const Record*>(a);
  const auto* second = static_cast<const Record*>(b);
  if (first->serverRank != second->serverRank) return first->serverRank < second->serverRank;
  if (first->placeOrder != second->placeOrder) return first->placeOrder < second->placeOrder;
  const size_t sharedPrefix = std::min<size_t>({first->nameLength, second->nameLength, NAME_PREFIX_BYTES});
  const int prefixOrder = memcmp(first->namePrefix, second->namePrefix, sharedPrefix);
  if (prefixOrder != 0) return prefixOrder < 0;
  // One name ends within the prefix: it is the start of the other one, or the same.
  if (first->nameLength <= NAME_PREFIX_BYTES || second->nameLength <= NAME_PREFIX_BYTES) {
    return first->nameLength < second->nameLength;
  }
  char firstName[MAX_NAME_BYTES];
  char secondName[MAX_NAME_BYTES];
  if (!readNameOf(*namesFileOfBuild, *first, firstName) || !readNameOf(*namesFileOfBuild, *second, secondName)) {
    nameReadFailed = true;
    return first->nameOffset < second->nameOffset;
  }
  const int order = memcmp(firstName, secondName, std::min(first->nameLength, second->nameLength));
  return order != 0 ? order < 0 : first->nameLength < second->nameLength;
}

bool isKeyBefore(const void* a, const void* b) {
  return *static_cast<const uint32_t*>(a) < *static_cast<const uint32_t*>(b);
}
}  // namespace

WallpaperImageList::~WallpaperImageList() { closeAndRemoveFiles(); }

void WallpaperImageList::closeAndRemoveFiles() {
  recordSorter.reset();
  keySorter.reset();
  if (namesFileOfBuild == &namesFile) namesFileOfBuild = nullptr;
  if (namesFile) namesFile.close();
  if (recordsFile) recordsFile.close();
  if (keysFile) keysFile.close();
  for (const char* path : {NAMES_PATH, RECORDS_PATH, RECORD_RUNS_PATH, KEYS_PATH, KEY_RUNS_PATH}) {
    if (Storage.exists(path)) Storage.remove(path);
  }
  namesSize = 0;
  imageCount = 0;
}

void WallpaperImageList::closeAndRemoveFilesAndStartBuilding() {
  closeAndRemoveFiles();
  recordSorter.emplace(sizeof(Record), isRecordBefore, RECORD_RUNS_PATH);
  keySorter.emplace(sizeof(uint32_t), isKeyBefore, KEY_RUNS_PATH);
  buildFailed = !recordSorter->isReady() || !keySorter->isReady() ||
                !Storage.openFileForWrite("WPL", NAMES_PATH, namesFile);
  namesFileOfBuild = &namesFile;
  nameReadFailed = false;
}

void WallpaperImageList::append(const Image& image, const uint16_t serverRank, const uint32_t previewKey) {
  if (buildFailed) return;
  Record record{};
  record.nameOffset = namesSize;
  record.nameLength = static_cast<uint16_t>(image.name.size());
  record.serverRank = serverRank;
  record.placeOrder = placeOrderOf(image);
  record.place = static_cast<uint8_t>(image.place);
  record.slotIndex = static_cast<uint8_t>(image.slotIndex);
  memcpy(record.namePrefix, image.name.data(), std::min(image.name.size(), NAME_PREFIX_BYTES));
  // The sort may have read names since the last append, so the place to write is set every time.
  if (image.name.size() >= MAX_NAME_BYTES || !namesFile.seek(namesSize) ||
      namesFile.write(image.name.data(), image.name.size()) != image.name.size() ||
      !recordSorter->addRecordAndWriteRunWhenFull(&record) || !keySorter->addRecordAndWriteRunWhenFull(&previewKey)) {
    buildFailed = true;
    return;
  }
  namesSize += record.nameLength;
}

bool WallpaperImageList::sortAndFinishBuilding() {
  const bool built = !buildFailed && Storage.openFileForWrite("WPL", RECORDS_PATH, recordsFile) &&
                     recordSorter->writeSortedRecordsAndRemoveRunFile(recordsFile) &&
                     Storage.openFileForWrite("WPL", KEYS_PATH, keysFile) &&
                     keySorter->writeSortedRecordsAndRemoveRunFile(keysFile) && !nameReadFailed;
  const uint32_t builtCount = built ? recordSorter->recordCount() : 0;
  recordSorter.reset();
  keySorter.reset();
  namesFileOfBuild = nullptr;
  if (!built) {
    LOG_ERR("WPL", "Could not build the list of images");
    closeAndRemoveFiles();
    return false;
  }
  imageCount = builtCount;
  return true;
}

bool WallpaperImageList::readImageAt(const uint32_t position, Image& image) {
  Record record;
  char name[MAX_NAME_BYTES];
  if (!recordsFile.seek(position * sizeof(record)) ||
      recordsFile.read(&record, sizeof(record)) != static_cast<int>(sizeof(record)) ||
      !readNameOf(namesFile, record, name)) {
    return false;
  }
  image.name.assign(name, record.nameLength);
  image.place = static_cast<Place>(record.place);
  image.slotIndex = record.slotIndex;
  return true;
}

int WallpaperImageList::positionOfName(const std::string& name) {
  Record records[RECORDS_PER_READ];
  char storedName[MAX_NAME_BYTES];
  const size_t prefixLength = std::min(name.size(), NAME_PREFIX_BYTES);
  for (uint32_t first = 0; first < imageCount; first += RECORDS_PER_READ) {
    const uint32_t readCount = std::min(RECORDS_PER_READ, imageCount - first);
    const size_t byteCount = readCount * sizeof(Record);
    if (!recordsFile.seek(first * sizeof(Record)) || recordsFile.read(records, byteCount) != static_cast<int>(byteCount)) {
      return -1;
    }
    for (uint32_t i = 0; i < readCount; ++i) {
      const Record& record = records[i];
      if (record.nameLength != name.size() || memcmp(record.namePrefix, name.data(), prefixLength) != 0) continue;
      if (name.size() <= NAME_PREFIX_BYTES) return static_cast<int>(first + i);
      if (!readNameOf(namesFile, record, storedName)) return -1;
      if (memcmp(storedName, name.data(), name.size()) == 0) return static_cast<int>(first + i);
    }
  }
  return -1;
}

bool WallpaperImageList::hasPreviewKey(const uint32_t key) {
  uint32_t low = 0;
  uint32_t high = imageCount;
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    uint32_t stored;
    if (!keysFile.seek(middle * sizeof(stored)) || keysFile.read(&stored, sizeof(stored)) != static_cast<int>(sizeof(stored))) {
      return true;
    }
    if (stored == key) return true;
    if (stored < key) {
      low = middle + 1;
    } else {
      high = middle;
    }
  }
  return false;
}
