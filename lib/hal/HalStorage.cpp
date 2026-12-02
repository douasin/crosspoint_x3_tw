#include "HalStorage.h"

#include <BoardConfig.h>
#include <FS.h>  // need to be included before SdFat.h for compatibility with FS.h's File class
#include <Logging.h>
#include <Preferences.h>
#include <SDCardManager.h>
#include <esp_heap_caps.h>
#if FREEINK_CAP_USB_MSC
#include <UsbMassStorage.h>
#endif

#include <cassert>

#define SDCard SDCardManager::getInstance()

namespace {
#if FREEINK_CAP_USB_MSC
freeink::UsbMassStorage usbMassStorage;
#endif

// How long the card is left alone between the last write and a restart.
constexpr uint32_t CARD_SETTLE_BEFORE_RESTART_MS = 100;
// How long the card's supply is given after its rail is switched on, before the first command.
constexpr uint32_t CARD_SUPPLY_SETTLE_MS = 100;
constexpr uint32_t X3_CARD_SPI_HZ = 20000000;

// Whether a session is in progress, kept in the chip's own flash (NVS) so that it does not depend
// on the card it describes. Written twice per session: open at boot, closed at an orderly end.
constexpr char SESSION_NAMESPACE[] = "storage";
constexpr char SESSION_OPEN_KEY[] = "open";

bool readSessionOpenFlag() {
  Preferences preferences;
  if (!preferences.begin(SESSION_NAMESPACE, true)) return false;  // never written: no session before this one
  const bool sessionOpen = preferences.getBool(SESSION_OPEN_KEY, false);
  preferences.end();
  return sessionOpen;
}

void writeSessionOpenFlag(const bool sessionOpen) {
  Preferences preferences;
  if (!preferences.begin(SESSION_NAMESPACE, false)) {
    LOG_ERR("SD", "Cannot record the storage session state");
    return;
  }
  preferences.putBool(SESSION_OPEN_KEY, sessionOpen);
  preferences.end();
}

// While a file is being replaced, the file it replaces is kept beside it under this suffix.
constexpr char REPLACED_FILE_BACKUP_SUFFIX[] = ".cpold";

// Empty when `path` is itself the name of such a backup.
std::string backupPathOfReplacedFile(const char* path) {
  const std::string_view name(path);
  const std::string_view suffix(REPLACED_FILE_BACKUP_SUFFIX);
  if (name.size() >= suffix.size() && name.substr(name.size() - suffix.size()) == suffix) return {};
  return std::string(name) + REPLACED_FILE_BACKUP_SUFFIX;
}

// For a file that is not there: puts back the backup a replace left when it was interrupted
// between moving the old file aside and moving the new one in. True when the file is there now.
// Call with the storage lock held.
bool restoreMissingFileFromBackupOfInterruptedReplace(const char* path) {
  const std::string backupPath = backupPathOfReplacedFile(path);
  if (backupPath.empty() || !SDCard.exists(backupPath.c_str())) return false;
  if (!SDCard.rename(backupPath.c_str(), path)) {
    LOG_ERR("SD", "Cannot put back %s from its backup", path);
    return false;
  }
  LOG_INF("SD", "Put back %s from the backup an interrupted replace left", path);
  return true;
}

// Call with the storage lock held.
void removeBackupOfReplacedFile(const char* path) {
  const std::string backupPath = backupPathOfReplacedFile(path);
  if (!backupPath.empty() && SDCard.exists(backupPath.c_str())) SDCard.remove(backupPath.c_str());
}
}  // namespace

HalStorage HalStorage::instance;

// Called by the SD card driver after each attempt at a sector transfer that failed (see
// scripts/sdfat_patches/0004). The driver attempts the transfer again after this returns, up to
// its limit; `attempt` counts from 1. errorCode and errorData are SdFat's sdErrorCode() and
// sdErrorData() of the failed attempt.
extern "C" void sdSectorTransferFailed(const bool writing, const uint32_t sector, const uint32_t count,
                                       const uint8_t errorCode, const uint32_t errorData, const uint8_t attempt) {
  static uint32_t failedAttemptCount = 0;
  failedAttemptCount++;
  LOG_ERR("SD", "%s of %u sector(s) at %u failed: attempt %u, error 0x%02X data 0x%02X, %u failed attempts since boot",
          writing ? "Write" : "Read", static_cast<unsigned>(count), static_cast<unsigned>(sector),
          static_cast<unsigned>(attempt), static_cast<unsigned>(errorCode), static_cast<unsigned>(errorData),
          static_cast<unsigned>(failedAttemptCount));
}

HalStorage::HalStorage() {
  // Recursive so the same task can re-enter StorageLock without self-deadlock.
  // openFileForRead/Write take the lock and then assign to a HalFile&
  // out-param; if that out-param already held an Impl, its destructor takes
  // the lock again to close the prior FsFile under serialization (see
  // HalFile::Impl::~Impl below). Priority inheritance still applies to
  // recursive mutexes.
  storageMutex = xSemaphoreCreateRecursiveMutex();
  assert(storageMutex != nullptr);
}

// Setup calls begin() before any storage users start. Sets the card's bus speed for the board,
// powers the card's rail and waits for the supply to settle, mounts the card, and holds the rail
// on for as long as the firmware is awake.
bool HalStorage::begin() {
  // The X3's card runs in SPI mode at its default speed, which the SD specification limits to
  // 25 MHz; at the card manager's 40 MHz default, transfers failed now and then.
  if (BoardConfig::ACTIVE.board == BoardConfig::Board::XteinkX3 ||
      BoardConfig::ACTIVE.board == BoardConfig::Board::XteinkX3Uc8279) {
    BoardConfig::ACTIVE.sd.spiHz = X3_CARD_SPI_HZ;
  }
#if !FREEINK_SD_SDMMC
  const int8_t railPin = BoardConfig::ACTIVE.sd.powerEnable;
  if (railPin >= 0) {
    const auto railGpio = static_cast<gpio_num_t>(railPin);
    const uint8_t onLevel = BoardConfig::ACTIVE.sd.powerActiveHigh ? HIGH : LOW;
    // Set to ON while a hold from before the reset is still in force, and the hold released only
    // after: a pin held OFF (the sleep path) goes straight to ON, and a pin held ON (below)
    // never leaves it, so the card keeps its power through a restart.
    gpio_set_level(railGpio, onLevel);
    pinMode(railPin, OUTPUT);
    digitalWrite(railPin, onLevel);
    gpio_hold_dis(railGpio);
    // A card whose rail was down needs the supply to settle before the first command.
    delay(CARD_SUPPLY_SETTLE_MS);
  }
#endif
  const bool mounted = SDCard.begin();
  LOG_INF("SD", "Card mounted: %d, bus speed setting %u Hz (0 is the card manager's default)", static_cast<int>(mounted),
          static_cast<unsigned>(BoardConfig::ACTIVE.sd.spiHz));
#if !FREEINK_SD_SDMMC
  // Held at ON while awake, so that a reset does not take the card's power away in the middle
  // of whatever it was doing. The sleep paths release the hold before they cut the rail.
  if (railPin >= 0) gpio_hold_en(static_cast<gpio_num_t>(railPin));
#endif
  return mounted;
}

// For the rest of the methods, we acquire the mutex to ensure thread safety

class HalStorage::StorageLock {
 public:
  StorageLock() { xSemaphoreTakeRecursive(HalStorage::getInstance().storageMutex, portMAX_DELAY); }
  ~StorageLock() { xSemaphoreGiveRecursive(HalStorage::getInstance().storageMutex); }
};

void HalStorage::prepareForDeepSleep() {
  StorageLock lock;
  if (SDCard.shutdown()) writeSessionOpenFlag(false);
}

void HalStorage::syncFilesystemAndMarkSessionClosedAndRestart() {
  // Held until the restart: no task starts another storage operation behind the sync.
  StorageLock lock;
  if (SDCard.shutdown()) {
    writeSessionOpenFlag(false);
  } else {
    LOG_ERR("SD", "File system could not be written back before the restart");
  }
  delay(CARD_SETTLE_BEFORE_RESTART_MS);
  ESP.restart();
  while (true) {
  }
}

bool HalStorage::isLastSessionClosedInOrder() {
  static const bool lastSessionClosedInOrder = !readSessionOpenFlag();
  return lastSessionClosedInOrder;
}

void HalStorage::markSessionOpen() {
  // Read first: the answer about the last session must be taken before the flag is overwritten.
  if (!isLastSessionClosedInOrder()) return;  // the flag already says open
  writeSessionOpenFlag(true);
}

bool HalStorage::beginUsbDrive() {
#if FREEINK_CAP_USB_MSC
  StorageLock lock;
  auto* const blockDevice = SDCard.detachFilesystemForRawAccess();
  if (!blockDevice) {
    LOG_ERR("USB", "USB Drive requires a mounted SD filesystem");
    return false;
  }

  if (!usbMassStorage.begin(blockDevice)) {
    LOG_ERR("USB", "USB Drive MSC initialization failed");
    if (!SDCard.begin()) {
      LOG_ERR("USB", "Unable to remount SD card after USB Drive startup failure");
    }
    return false;
  }
  return true;
#else
  return false;
#endif
}

bool HalStorage::disconnectUsbDriveHost() {
#if FREEINK_CAP_USB_MSC
  StorageLock lock;
  return usbMassStorage.disconnectHost();
#else
  return false;
#endif
}

bool HalStorage::usbDriveHostSuspended() const {
#if FREEINK_CAP_USB_MSC
  StorageLock lock;
  return usbMassStorage.hostSuspended();
#else
  return false;
#endif
}

void HalStorage::endUsbDrive() {
#if FREEINK_CAP_USB_MSC
  StorageLock lock;
  usbMassStorage.end();
#endif
}

UsbDriveState HalStorage::usbDriveState() const {
#if FREEINK_CAP_USB_MSC
  StorageLock lock;
  switch (usbMassStorage.state()) {
    case freeink::UsbMassStorageState::WaitingForHost:
      return UsbDriveState::WaitingForHost;
    case freeink::UsbMassStorageState::Connected:
    case freeink::UsbMassStorageState::Accessed:
      return UsbDriveState::Connected;
    case freeink::UsbMassStorageState::Ejected:
      return UsbDriveState::Ejected;
    case freeink::UsbMassStorageState::Disconnected:
      return UsbDriveState::Disconnected;
    case freeink::UsbMassStorageState::IoError:
      return UsbDriveState::IoError;
    case freeink::UsbMassStorageState::Idle:
      break;
  }
#endif
  return UsbDriveState::Unsupported;
}

#define HAL_STORAGE_WRAPPED_CALL(method, ...) \
  HalStorage::StorageLock lock;               \
  return SDCard.method(__VA_ARGS__);

uint64_t HalStorage::sdTotalBytes() { HAL_STORAGE_WRAPPED_CALL(sdTotalBytes); }
bool HalStorage::sdUsedBytes(uint64_t& usedBytes) { HAL_STORAGE_WRAPPED_CALL(sdUsedBytes, usedBytes); }

String HalStorage::readFile(const char* path) { HAL_STORAGE_WRAPPED_CALL(readFile, path); }

bool HalStorage::readFileToStream(const char* path, Print& out, size_t chunkSize) {
  HAL_STORAGE_WRAPPED_CALL(readFileToStream, path, out, chunkSize);
}

// Composed of already-locked HalStorage/HalFile operations; needs no
// StorageLock of its own.
bool HalStorage::readFileToString(const char* moduleName, const std::string& path, size_t cap, std::string& out) {
  out.clear();
  HalFile file;
  if (!openFileForRead(moduleName, path, file)) return false;
  if (file.isDirectory()) return false;
  const size_t size = file.fileSize();
  if (size == 0 || size > cap) return false;
  // string growth is a bare allocation under -fno-exceptions; probe first so
  // a large file on a fragmented heap fails soft instead of abort()ing.
  if (heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) < size + 512) {
    LOG_ERR(moduleName, "readFileToString OOM: %u bytes for %s", static_cast<unsigned>(size), path.c_str());
    return false;
  }
  out.resize(size);
  return file.read(out.data(), size) == static_cast<int>(size);
}

// Written beside the target and moved in by replaceFile only when complete: a short write, or
// an interruption at any point, leaves the previous file in place.
bool HalStorage::writeFile(const char* path, const String& content) {
  StorageLock lock;
  const std::string temporaryPath = std::string(path) + ".tmp";
  FsFile file;
  if (!SDCard.openFileForWrite("SD", temporaryPath.c_str(), file)) return false;
  const bool complete = file.print(content) == content.length();
  if (!file.close() || !complete || !replaceFile(temporaryPath.c_str(), path)) {
    LOG_ERR("SD", "Could not write %s; the previous file is kept", path);
    SDCard.remove(temporaryPath.c_str());
    return false;
  }
  return true;
}

bool HalStorage::ensureDirectoryExists(const char* path) { HAL_STORAGE_WRAPPED_CALL(ensureDirectoryExists, path); }

class HalFile::Impl {
 public:
  Impl(FsFile&& fsFile) : file(std::move(fsFile)) {}
  // SdFat is not thread-safe; FsFile::close() touches SD/SPI and must run
  // under StorageLock or it races SdSpiCard::m_spiActive across tasks and
  // trips FreeRTOS's xTaskPriorityDisinherit assert. The FsFile member
  // destructor (DESTRUCTOR_CLOSES_FILE=1) will close() again after the lock
  // releases, but close() on an already-closed FsFile is a no-op. See SdFat
  // issue #518 and the HAL note in CLAUDE.md.
  ~Impl() {
    HalStorage::StorageLock lock;
    file.close();
  }
  FsFile file;
};

HalFile::HalFile() = default;
HalFile::HalFile(std::unique_ptr<Impl> impl) : impl(std::move(impl)) {}
HalFile::~HalFile() = default;
HalFile::HalFile(HalFile&&) = default;
HalFile& HalFile::operator=(HalFile&&) = default;

HalFile HalStorage::open(const char* path, const oflag_t oflag) {
  StorageLock lock;  // ensure thread safety for the duration of this function
  return HalFile(std::make_unique<HalFile::Impl>(SDCard.open(path, oflag)));
}

bool HalStorage::mkdir(const char* path, const bool pFlag) { HAL_STORAGE_WRAPPED_CALL(mkdir, path, pFlag); }

bool HalStorage::exists(const char* path) {
  StorageLock lock;
  return SDCard.exists(path) || restoreMissingFileFromBackupOfInterruptedReplace(path);
}

bool HalStorage::remove(const char* path) {
  StorageLock lock;
  const bool removed = SDCard.remove(path);
  // A backup left behind must not bring the file back after it was removed on purpose.
  removeBackupOfReplacedFile(path);
  return removed;
}

bool HalStorage::rename(const char* oldPath, const char* newPath) {
  StorageLock lock;
  if (!SDCard.exists(oldPath)) restoreMissingFileFromBackupOfInterruptedReplace(oldPath);
  const bool renamed = SDCard.rename(oldPath, newPath);
  if (renamed) removeBackupOfReplacedFile(oldPath);
  return renamed;
}

// At every moment the card holds the whole old file or the whole new one under a name from which
// it is found again: the old file is moved aside, the new one moved in, and only then is the old
// one removed. A replace interrupted in between is undone by
// restoreMissingFileFromBackupOfInterruptedReplace the next time the file is asked for.
bool HalStorage::replaceFile(const char* tmpPath, const char* path) {
  StorageLock lock;
  const std::string backupPath = backupPathOfReplacedFile(path);
  if (backupPath.empty()) return SDCard.replaceFile(tmpPath, path);
  if (!SDCard.exists(path)) {
    if (!SDCard.rename(tmpPath, path)) return false;
    removeBackupOfReplacedFile(path);
    return true;
  }
  if (SDCard.exists(backupPath.c_str())) SDCard.remove(backupPath.c_str());
  // The longer name may not fit (a file name is limited to 255 characters): replace without a backup.
  if (!SDCard.rename(path, backupPath.c_str())) return SDCard.replaceFile(tmpPath, path);
  if (!SDCard.rename(tmpPath, path)) {
    SDCard.rename(backupPath.c_str(), path);
    return false;
  }
  if (!SDCard.remove(backupPath.c_str())) LOG_ERR("SD", "Cannot remove %s", backupPath.c_str());
  return true;
}

bool HalStorage::rmdir(const char* path) { HAL_STORAGE_WRAPPED_CALL(rmdir, path); }

bool HalStorage::openFileForRead(const char* moduleName, const char* path, HalFile& file) {
  StorageLock lock;  // ensure thread safety for the duration of this function
  FsFile fsFile;
  bool ok = SDCard.openFileForRead(moduleName, path, fsFile);
  if (!ok && restoreMissingFileFromBackupOfInterruptedReplace(path)) {
    ok = SDCard.openFileForRead(moduleName, path, fsFile);
  }
  file = HalFile(std::make_unique<HalFile::Impl>(std::move(fsFile)));
  return ok;
}

bool HalStorage::openFileForRead(const char* moduleName, const std::string& path, HalFile& file) {
  return openFileForRead(moduleName, path.c_str(), file);
}

bool HalStorage::openFileForWrite(const char* moduleName, const char* path, HalFile& file) {
  StorageLock lock;  // ensure thread safety for the duration of this function
  FsFile fsFile;
  bool ok = SDCard.openFileForWrite(moduleName, path, fsFile);
  file = HalFile(std::make_unique<HalFile::Impl>(std::move(fsFile)));
  return ok;
}

bool HalStorage::openFileForWrite(const char* moduleName, const std::string& path, HalFile& file) {
  return openFileForWrite(moduleName, path.c_str(), file);
}

bool HalStorage::openFileForWrite(const char* moduleName, const String& path, HalFile& file) {
  return openFileForWrite(moduleName, path.c_str(), file);
}

bool HalStorage::removeDir(const char* path) { HAL_STORAGE_WRAPPED_CALL(removeDir, path); }

// HalFile implementation
// Allow doing file operations while ensuring thread safety via HalStorage's mutex.
// Please keep the list below in sync with the HalFile.h header

#define HAL_FILE_WRAPPED_CALL(method, ...) \
  HalStorage::StorageLock lock;            \
  assert(impl != nullptr);                 \
  return impl->file.method(__VA_ARGS__);

#define HAL_FILE_FORWARD_CALL(method, ...) \
  assert(impl != nullptr);                 \
  return impl->file.method(__VA_ARGS__);

void HalFile::flush() { HAL_FILE_WRAPPED_CALL(flush, ); }
bool HalFile::sync() { HAL_FILE_WRAPPED_CALL(sync, ); }
size_t HalFile::getName(char* name, size_t len) { HAL_FILE_WRAPPED_CALL(getName, name, len); }
size_t HalFile::size() { HAL_FILE_FORWARD_CALL(size, ); }              // already thread-safe, no need to wrap
size_t HalFile::fileSize() { HAL_FILE_FORWARD_CALL(fileSize, ); }      // already thread-safe, no need to wrap
uint64_t HalFile::fileSize64() { HAL_FILE_FORWARD_CALL(fileSize, ); }  // already thread-safe, no need to wrap
uint32_t HalFile::modificationTime() {
  HalStorage::StorageLock lock;
  uint16_t date = 0;
  uint16_t time = 0;
  if (!impl || !impl->file.getModifyDateTime(&date, &time) || date == 0) return 0;
  return (static_cast<uint32_t>(date) << 16) | time;
}
bool HalFile::seek(size_t pos) { HAL_FILE_WRAPPED_CALL(seekSet, pos); }
bool HalFile::seek64(uint64_t pos) { HAL_FILE_WRAPPED_CALL(seekSet, pos); }
bool HalFile::seekCur(int64_t offset) { HAL_FILE_WRAPPED_CALL(seekCur, offset); }
bool HalFile::seekSet(size_t offset) { HAL_FILE_WRAPPED_CALL(seekSet, offset); }
bool HalFile::truncate(const uint64_t length) { HAL_FILE_WRAPPED_CALL(truncate, length); }
int HalFile::available() const { HAL_FILE_WRAPPED_CALL(available, ); }
size_t HalFile::position() const { HAL_FILE_WRAPPED_CALL(position, ); }
int HalFile::read(void* buf, size_t count) { HAL_FILE_WRAPPED_CALL(read, buf, count); }
int HalFile::read() { HAL_FILE_WRAPPED_CALL(read, ); }
size_t HalFile::write(const uint8_t* buf, size_t count) { HAL_FILE_WRAPPED_CALL(write, buf, count); }
size_t HalFile::write(const void* buf, size_t count) { HAL_FILE_WRAPPED_CALL(write, buf, count); }
size_t HalFile::write(uint8_t b) { HAL_FILE_WRAPPED_CALL(write, b); }
bool HalFile::isDirectory() const { HAL_FILE_FORWARD_CALL(isDirectory, ); }  // already thread-safe, no need to wrap
void HalFile::rewindDirectory() { HAL_FILE_WRAPPED_CALL(rewindDirectory, ); }
bool HalFile::close() { HAL_FILE_WRAPPED_CALL(close, ); }
HalFile HalFile::openNextFile() {
  HalStorage::StorageLock lock;
  assert(impl != nullptr);
  return HalFile(std::make_unique<Impl>(impl->file.openNextFile()));
}
bool HalFile::isOpen() const { return impl != nullptr && impl->file.isOpen(); }  // already thread-safe, no need to wrap
HalFile::operator bool() const { return isOpen(); }
