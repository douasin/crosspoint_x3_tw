#include "BookProgress.h"

#include <Epub.h>
#include <FsHelpers.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <Utf8.h>
#include <Xtc.h>

#include <algorithm>
#include <cstdio>

#include "util/ReadingDisplay.h"

namespace {
// How much of a chapter's title the book card shows as the place: twelve CJK characters.
constexpr int MAX_BOOK_CARD_PLACE_TITLE_BYTES = 36;

uint32_t readLe32(const uint8_t* p) {
  return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
}  // namespace

std::string folderNameOfBookAt(const std::string& path) {
  const size_t slash = path.find_last_of('/');
  if (slash == std::string::npos || slash == 0) return {};
  const size_t before = path.find_last_of('/', slash - 1);
  return path.substr(before == std::string::npos ? 0 : before + 1, slash - (before == std::string::npos ? 0 : before + 1));
}

std::string loadBookPlace(const std::string& path) {
  const reading_display::Kind kind = reading_display::kindOfBookAt(path);
  if (kind == reading_display::Kind::None || !FsHelpers::hasReflowableBookExtension(path)) return {};
  // Metadata objects exceed the stack budget.
  auto epub = makeUniqueNoThrow<Epub>(path, "/.crosspoint");
  if (!epub) {
    LOG_ERR("HOME", "OOM: place metadata");
    return {};
  }
  uint8_t data[10]{};
  HalFile file;
  if (!Storage.openFileForRead("HOME", epub->getCachePath() + "/progress.bin", file)) return {};
  const int size = file.read(data, sizeof(data));
  file.close();
  if (size != 4 && size != 6 && size != 10) return {};
  if (!epub->load(false, true)) return {};
  const int spine = data[0] | (data[1] << 8);
  const int tocIndex = spine < epub->getSpineItemsCount() ? epub->getTocIndexForSpineIndex(spine) : -1;
  const int fileNumber = reading_display::leadingNumberOfFileAt(path);
  char place[64] = "";
  if (kind == reading_display::Kind::Chapter) {
    // The file's name starts with the number of its first chapter.
    if (tocIndex != -1) snprintf(place, sizeof(place), tr(STR_BOOK_CARD_PLACE_CHAPTER_FORMAT), fileNumber + tocIndex);
  } else if (tocIndex != -1) {
    // The chapter goes by what its own title calls it, as on the reading screen: counting the
    // volume's contents would number a prologue or an afterword as chapters. A title that names
    // no chapter is shown itself, cut to MAX_BOOK_CARD_PLACE_TITLE_BYTES.
    char volume[24];
    snprintf(volume, sizeof(volume), tr(STR_BOOK_CARD_PLACE_VOLUME_FORMAT), fileNumber);
    const std::string chapterTitle = epub->getTocItem(tocIndex).title;
    const std::string label = reading_display::chapterLabelAtStartOf(chapterTitle);
    if (label.empty()) {
      const int titleBytes = static_cast<int>(chapterTitle.size());
      const int shownBytes =
          utf8SafeTruncateBuffer(chapterTitle.data(), std::min(titleBytes, MAX_BOOK_CARD_PLACE_TITLE_BYTES));
      snprintf(place, sizeof(place), "%s %.*s%s", volume, shownBytes, chapterTitle.c_str(),
               shownBytes < titleBytes ? "\xE2\x80\xA6" : "");
    } else {
      snprintf(place, sizeof(place), "%s %s", volume, label.c_str());
    }
  } else {
    snprintf(place, sizeof(place), tr(STR_BOOK_CARD_PLACE_VOLUME_FORMAT), fileNumber);
  }
  return place;
}

int loadBookProgress(const std::string& path) {
  uint8_t data[10]{};
  if (FsHelpers::hasReflowableBookExtension(path)) {
    // Metadata objects exceed the stack budget; only the featured book is loaded, once per entry.
    auto epub = makeUniqueNoThrow<Epub>(path, "/.crosspoint");
    if (!epub) {
      LOG_ERR("HOME", "OOM: progress metadata");
      return -1;
    }
    HalFile file;
    if (!Storage.openFileForRead("HOME", epub->getCachePath() + "/progress.bin", file)) return -1;
    const int size = file.read(data, sizeof(data));
    file.close();
    if (size != 4 && size != 6 && size != 10) return -1;
    if (!epub->load(false, true)) return -1;
    const int spine = data[0] | (data[1] << 8);
    const int page = data[2] | (data[3] << 8);
    const int total = size >= 6 ? data[4] | (data[5] << 8) : 0;
    if (epub->getSpineItemsCount() <= 0 || epub->getBookSize() == 0) return -1;
    if (spine == epub->getSpineItemsCount()) return 100;
    if (spine > epub->getSpineItemsCount()) return -1;
    const float fraction = total > 0 && page != UINT16_MAX ? std::clamp(float(page) / total, 0.0f, 1.0f) : 0;
    return std::clamp(static_cast<int>(epub->calculateProgress(spine, fraction) * 100 + 0.5f), 0, 100);
  }
  if (FsHelpers::hasXtcExtension(path)) {
    auto xtc = makeUniqueNoThrow<Xtc>(path, "/.crosspoint");
    if (!xtc) {
      LOG_ERR("HOME", "OOM: XTC progress metadata");
      return -1;
    }
    HalFile file;
    if (!Storage.openFileForRead("HOME", xtc->getCachePath() + "/progress.bin", file) || file.read(data, 4) != 4)
      return -1;
    file.close();
    if (!xtc->load()) return -1;
    const uint32_t page = readLe32(data);
    if (xtc->getPageCount() == 0) return -1;
    if (page >= xtc->getPageCount()) return 100;
    return xtc->calculateProgress(page);
  }
  return -1;
}
