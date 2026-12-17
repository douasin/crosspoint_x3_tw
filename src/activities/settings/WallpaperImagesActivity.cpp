#include "WallpaperImagesActivity.h"

#include <Bitmap.h>
#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <utility>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "activities/util/ConfirmationActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "sync/LibrarySync.h"
#include "util/BookCacheUtils.h"
#include "util/FixedSleepImage.h"
#include "util/WallpaperLayout.h"
#include "util/WallpaperSlots.h"

namespace {
constexpr char ROTATION_DIR[] = "/sleep";
constexpr char ROTATION_HIDDEN_DIR[] = "/.sleep";
// Images kept on the card but left out of the rotation.
constexpr char OFF_DIR[] = "/sleep_off";
constexpr size_t MAX_FILE_NAME_LEN = 256;
// How many stored previews are removed before the folder is looked through again.
constexpr size_t PREVIEWS_REMOVED_PER_PASS = 16;

// Layout. The picture takes this share of the screen height; the actions sit below it.
constexpr int PICTURE_AREA_PERCENT = 80;
constexpr int ARROW_COLUMN_WIDTH = 40;
constexpr int PICTURE_TOP_MARGIN = 10;
constexpr int CAPTION_GAP = 6;
// The sample text under a picture drawn the way a sleep draws it over the current screen.
constexpr int SAMPLE_TEXT_MARGIN = 8;
constexpr int SAMPLE_TEXT_LINE_GAP = 6;

// Fills the area with lines of `text`, repeated, broken wherever a line is full.
void drawSampleTextIn(const GfxRenderer& renderer, const char* text, const int x, const int y, const int width,
                      const int height) {
  const int lineHeight = renderer.getLineHeight(UI_10_FONT_ID);
  const int lineWidth = width - 2 * SAMPLE_TEXT_MARGIN;
  const size_t textLength = strlen(text);
  if (textLength == 0 || lineWidth <= 0) return;
  // Every character of the text, measured once: a line is as wide as its characters together.
  struct Character {
    std::string bytes;
    int width;
  };
  std::vector<Character> characters;
  for (size_t at = 0; at < textLength;) {
    // One character of UTF-8: its first byte and the continuation bytes after it.
    size_t length = 1;
    while (at + length < textLength && (static_cast<uint8_t>(text[at + length]) & 0xC0) == 0x80) length++;
    std::string bytes(text + at, length);
    const int width = renderer.getTextWidth(UI_10_FONT_ID, bytes.c_str());
    characters.push_back(Character{std::move(bytes), width});
    at += length;
  }
  std::string line;
  int widthOfLine = 0;
  size_t next = 0;
  for (int lineY = y + SAMPLE_TEXT_MARGIN; lineY + lineHeight <= y + height - SAMPLE_TEXT_MARGIN;) {
    const Character& character = characters[next];
    if (!line.empty() && widthOfLine + character.width > lineWidth) {
      renderer.drawText(UI_10_FONT_ID, x + SAMPLE_TEXT_MARGIN, lineY, line.c_str());
      lineY += lineHeight + SAMPLE_TEXT_LINE_GAP;
      line.clear();
      widthOfLine = 0;
      continue;
    }
    line += character.bytes;
    widthOfLine += character.width;
    next = (next + 1) % characters.size();
  }
}
constexpr int ACTION_HEIGHT = 44;
constexpr int ACTION_GAP = 10;
constexpr int ACTION_SIDE_MARGIN = 12;
// How long the same image stays on the screen before it is shown again in true greys.
constexpr unsigned long TRUE_GREYS_DELAY_MS = 2000;
// Stored previews, one file per image, named by previewPathOf.
constexpr char PREVIEW_DIR[] = "/.crosspoint/wallpaper_previews";
// "WPP1": changes whenever the layout of a stored preview does.
constexpr uint32_t PREVIEW_FORMAT = 0x31505057;

// The number a stored preview is named by.
uint32_t previewKeyOf(const std::string& imagePath) {
  return static_cast<uint32_t>(std::hash<std::string>{}(imagePath));
}

std::string previewPathOf(const std::string& imagePath) {
  char name[16];
  snprintf(name, sizeof(name), "/%08x.bin", static_cast<unsigned>(previewKeyOf(imagePath)));
  return std::string(PREVIEW_DIR) + name;
}

// True when `name` is how previewPathOf names a file; `key` is then the number in it.
bool isPreviewFileName(const char* name, uint32_t& key) {
  char* end = nullptr;
  key = static_cast<uint32_t>(strtoul(name, &end, 16));
  return end == name + 8 && strcmp(end, ".bin") == 0;
}

// A name in `dir` that no file there uses: `name` itself, or `name` with _2, _3, ... before the extension.
std::string unusedPathIn(const char* dir, const std::string& name) {
  std::string candidate = std::string(dir) + "/" + name;
  const size_t dot = name.find_last_of('.');
  const std::string stem = dot == std::string::npos ? name : name.substr(0, dot);
  const std::string extension = dot == std::string::npos ? "" : name.substr(dot);
  for (int number = 2; Storage.exists(candidate.c_str()); ++number) {
    candidate = std::string(dir) + "/" + stem + "_" + std::to_string(number) + extension;
  }
  return candidate;
}
}  // namespace

WallpaperImagesActivity::WallpaperImagesActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : Activity("WallpaperImages", renderer, mappedInput) {}

void WallpaperImagesActivity::onEnter() {
  Activity::onEnter();
  loadEntries();
  removePreviewsWithoutImage();
  requestUpdate(true);
}

void WallpaperImagesActivity::appendImagesIn(const char* dirPath, const Place place, const int slotIndex) {
  auto dir = Storage.open(dirPath);
  if (!dir || !dir.isDirectory()) return;
  auto name = makeUniqueNoThrow<char[]>(MAX_FILE_NAME_LEN);
  if (!name) {
    LOG_ERR("WPI", "OOM: file name buffer");
    return;
  }
  for (auto file = dir.openNextFile(); file; file = dir.openNextFile()) {
    if (file.isDirectory()) continue;
    file.getName(name.get(), MAX_FILE_NAME_LEN);
    if (name[0] == '\0' || name[0] == '.' || !FsHelpers::hasBmpExtension(name.get())) continue;
    Bitmap bitmap(file);
    if (bitmap.parseHeaders() != BmpReaderError::Ok) continue;
    const Entry entry{name.get(), place, slotIndex};
    const int serverRank = library_sync::fetchedWallpaperRankOf(entry.name);
    images_.append(entry,
                   serverRank < 0 ? WallpaperImageList::NO_SERVER_RANK
                                  : static_cast<uint16_t>(std::min<int>(serverRank, WallpaperImageList::NO_SERVER_RANK - 1)),
                   previewKeyOf(pathOf(entry)));
  }
}

void WallpaperImagesActivity::loadEntries() {
  fixedPath_ = fixed_sleep_image::path();
  // The list puts the images that came from the server first, in the server's order, and the others in
  // the order of the folders below, by name within a folder.
  images_.closeAndRemoveFilesAndStartBuilding();
  appendImagesIn(ROTATION_HIDDEN_DIR, Place::RotationHidden);
  appendImagesIn(ROTATION_DIR, Place::Rotation);
  for (int slot = 0; slot < wallpaper_slots::SLOT_COUNT; ++slot) {
    appendImagesIn(wallpaper_slots::dirOf(slot).c_str(), Place::Slot, slot);
  }
  appendImagesIn(OFF_DIR, Place::Off);
  listFailed_ = !images_.sortAndFinishBuilding();
  entryCount_ = static_cast<int>(images_.count());
  setShownIndexAndReadShownEntry(entryCount_ == 0 ? 0 : std::min(shownIndex_, entryCount_ - 1));
  selectedAction_ = 0;
  pictureStale_ = true;
}

void WallpaperImagesActivity::setShownIndexAndReadShownEntry(const int index) {
  Entry entry;
  if (entryCount_ > 0 && !images_.readImageAt(static_cast<uint32_t>(index), entry)) {
    LOG_ERR("WPI", "Could not read image %d of the list", index);
  }
  const std::lock_guard<std::mutex> lock(shownEntryMutex_);
  shownIndex_ = index;
  shownEntry_ = std::move(entry);
}

void WallpaperImagesActivity::showEntryNamed(const std::string& name) {
  const int position = images_.positionOfName(name);
  if (position >= 0) setShownIndexAndReadShownEntry(position);
}

std::string WallpaperImagesActivity::pathOf(const Entry& entry) const {
  switch (entry.place) {
    case Place::RotationHidden:
      return std::string(ROTATION_HIDDEN_DIR) + "/" + entry.name;
    case Place::Slot:
      return wallpaper_slots::dirOf(entry.slotIndex) + "/" + entry.name;
    case Place::Off:
      return std::string(OFF_DIR) + "/" + entry.name;
    default:
      return std::string(ROTATION_DIR) + "/" + entry.name;
  }
}

bool WallpaperImagesActivity::isFixed(const Entry& entry) const {
  return !fixedPath_.empty() && pathOf(entry) == fixedPath_;
}

std::vector<WallpaperImagesActivity::Action> WallpaperImagesActivity::actionsFor(const bool fixed) {
  if (fixed) return {Action::MoveTo, Action::Unfix, Action::Delete};
  return {Action::MoveTo, Action::Fix, Action::Delete};
}

namespace {
std::string slotName(const int index) {
  char text[32];
  snprintf(text, sizeof(text), tr(STR_WALLPAPER_SLOT_FORMAT), index + 1);
  return text;
}
}  // namespace

void WallpaperImagesActivity::showMoveTargets(const Entry& entry) {
  // General rotation, each time slot, then out of use; the entry's current place starts selected.
  std::vector<std::string> targets;
  targets.reserve(wallpaper_slots::SLOT_COUNT + 2);
  targets.emplace_back(tr(STR_WALLPAPER_GENERAL));
  for (int slot = 0; slot < wallpaper_slots::SLOT_COUNT; ++slot) targets.push_back(slotName(slot));
  targets.emplace_back(tr(STR_WALLPAPER_UNUSED));
  const int lastIndex = wallpaper_slots::SLOT_COUNT + 1;
  const int current = entry.place == Place::Slot ? entry.slotIndex + 1 : entry.place == Place::Off ? lastIndex : 0;
  optionPopup.show(StrId::STR_WALLPAPER_MOVE_TO, std::move(targets), current,
                   [this, entry, current, lastIndex](const int selected) {
                     if (selected == current) return;
                     const std::string targetDir = selected == 0           ? ROTATION_DIR
                                                   : selected == lastIndex ? OFF_DIR
                                                                           : wallpaper_slots::dirOf(selected - 1);
                     moveEntryAndReload(entry, targetDir.c_str());
                   });
}

void WallpaperImagesActivity::moveEntryAndReload(const Entry& entry, const char* targetDir) {
  const std::string source = pathOf(entry);
  Storage.mkdir(targetDir);
  const std::string target = unusedPathIn(targetDir, entry.name);
  if (Storage.rename(source.c_str(), target.c_str())) {
    sleepImageChanged(source.c_str());
    // The image chosen for every sleep stays chosen where it went.
    if (source == fixedPath_) fixed_sleep_image::setPath(target);
    wallpaper_layout::markChangedNow();
  } else {
    LOG_ERR("WPI", "Move failed: %s -> %s", source.c_str(), target.c_str());
  }
  loadEntries();
  showEntryNamed(target.substr(target.find_last_of('/') + 1));
}

// Chooses the image shown on every sleep, or none with an empty path. The image itself is not touched.
void WallpaperImagesActivity::setFixedImagePathAndReload(const std::string& imagePath) {
  fixed_sleep_image::setPath(imagePath);
  wallpaper_layout::markChangedNow();
  fixedPath_ = fixed_sleep_image::path();
  // The caption and the actions of the shown image change with it.
  selectedAction_ = 0;
  pictureStale_ = true;
}

void WallpaperImagesActivity::confirmAndDeleteEntry(const Entry& entry) {
  const std::string path = pathOf(entry);
  auto confirmation = makeUniqueNoThrow<ConfirmationActivity>(renderer, mappedInput, tr(STR_DELETE), entry.name);
  if (!confirmation) {
    LOG_ERR("WPI", "OOM: ConfirmationActivity");
    return;
  }
  startActivityForResult(std::move(confirmation), [this, path](const ActivityResult& result) {
    if (!result.isCancelled) {
      if (Storage.remove(path.c_str())) {
        sleepImageChanged(path.c_str());
        if (path == fixedPath_) {
          fixed_sleep_image::setPath("");
          wallpaper_layout::markChangedNow();
        }
        // Removed on purpose: a sync must not take it for an image that went missing.
        library_sync::forgetFetchedWallpaper(path.substr(path.find_last_of('/') + 1));
      } else {
        LOG_ERR("WPI", "Delete failed: %s", path.c_str());
      }
      loadEntries();
    }
    // The confirmation dialog painted over this screen.
    pictureStale_ = true;
    requestUpdate(true);
  });
}

void WallpaperImagesActivity::runAction(const Action action) {
  const Entry entry = shownEntry_;
  switch (action) {
    case Action::MoveTo:
      showMoveTargets(entry);
      break;
    case Action::Unfix:
      setFixedImagePathAndReload("");
      break;
    case Action::Fix:
      setFixedImagePathAndReload(pathOf(entry));
      break;
    case Action::Delete:
      confirmAndDeleteEntry(entry);
      return;
  }
  requestUpdate();
}

void WallpaperImagesActivity::loop() {
  Activity::loop();
  if (optionPopup.isActive()) {
    // The popup paints over this screen; once it closes the whole screen is drawn again.
    pictureStale_ = true;
    optionPopup.handleInput(mappedInput, [this] { requestUpdate(); });
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    finish();
    return;
  }
  const int count = entryCount_;
  if (count == 0) return;

  if (!pictureStale_ && !trueGreysDue_ && !trueGreysOnScreen_ && millis() - picturePaintedAt_ >= TRUE_GREYS_DELAY_MS) {
    trueGreysDue_ = true;
    requestUpdate();
  }

  // Left of the first image is the last one.
  if (mappedInput.wasReleased(MappedInputManager::Button::Left) && count > 1) {
    setShownIndexAndReadShownEntry(shownIndex_ > 0 ? shownIndex_ - 1 : count - 1);
    selectedAction_ = 0;
    pictureStale_ = true;
    requestUpdate();
    return;
  }
  // Right of the last image is the first one.
  if (mappedInput.wasReleased(MappedInputManager::Button::Right) && count > 1) {
    setShownIndexAndReadShownEntry(shownIndex_ < count - 1 ? shownIndex_ + 1 : 0);
    selectedAction_ = 0;
    pictureStale_ = true;
    requestUpdate();
    return;
  }
  const auto actions = actionsFor(isFixed(shownEntry_));
  const int actionCount = static_cast<int>(actions.size());
  if (mappedInput.wasReleased(MappedInputManager::Button::Up)) {
    selectedAction_ = (selectedAction_ + actionCount - 1) % actionCount;
    requestUpdate();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Down)) {
    selectedAction_ = (selectedAction_ + 1) % actionCount;
    requestUpdate();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    runAction(actions[selectedAction_]);
  }
}

void WallpaperImagesActivity::render(RenderLock&&) {
  const int pageWidth = renderer.getScreenWidth();
  const int pageHeight = renderer.getScreenHeight();
  const int count = entryCount_;
  const int pictureAreaHeight = pageHeight * PICTURE_AREA_PERCENT / 100;
  const int hintsHeight = UITheme::getInstance().getMetrics().buttonHintsHeight;

  if (count == 0) {
    renderer.clearScreen();
    renderer.drawCenteredText(UI_12_FONT_ID, pageHeight / 2,
                              listFailed_ ? tr(STR_WALLPAPER_LIST_FAILED) : tr(STR_WALLPAPER_NO_IMAGES));
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    renderer.displayBuffer(HalDisplay::FAST_REFRESH);
    return;
  }

  if (optionPopup.processRender(renderer, mappedInput)) return;

  // Everything this frame shows is taken here, once. The stale mark is taken and cleared in the same step, so
  // a key pressed while this frame is painted marks the picture stale again for the next frame.
  const bool pictureStale = pictureStale_.exchange(false);
  Entry shownEntry;
  int shownIndex;
  {
    const std::lock_guard<std::mutex> lock(shownEntryMutex_);
    shownEntry = shownEntry_;
    shownIndex = shownIndex_;
  }
  const Shown shown{shownEntry, shownIndex, count, selectedAction_, isFixed(shownEntry)};
  if (!pictureStale && trueGreysDue_) {
    trueGreysDue_ = false;
    trueGreysOnScreen_ = true;
    displayFrameInTrueGreysOrGiveUpWhenKeysMovedOn(shown);
    return;
  }
  if (!pictureStale) {
    // Same image as the frame already holds: wipe only the band the actions sit in.
    renderer.fillRect(0, pictureAreaHeight, pageWidth, pageHeight - pictureAreaHeight - hintsHeight, false);
    drawActionRow(shown, pageWidth, pageHeight, pictureAreaHeight);
    renderer.displayBuffer(HalDisplay::FAST_REFRESH);
    return;
  }
  // The wait for true greys starts over; set before painting so it does not come due meanwhile.
  picturePaintedAt_ = millis();
  trueGreysDue_ = false;
  trueGreysOnScreen_ = false;
  renderer.clearScreen();
  drawPictureAndCaptionsAndButtonHintsAndActionRowAndKeepNewPreview(shown);
  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
  picturePaintedAt_ = millis();
  storeKeptPreview();
}

void WallpaperImagesActivity::drawPictureAndCaptionsAndButtonHintsAndActionRowAndKeepNewPreview(const Shown& shown) {
  const int pageWidth = renderer.getScreenWidth();
  const int pageHeight = renderer.getScreenHeight();
  const int pictureAreaHeight = pageHeight * PICTURE_AREA_PERCENT / 100;
  drawPictureAndCaptionsAndKeepNewPreview(shown, pageWidth, pictureAreaHeight);
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_SELECT), "<", ">");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  drawActionRow(shown, pageWidth, pageHeight, pictureAreaHeight);
}

// True when the keys have gone to another image or another action since `shown` was taken.
bool WallpaperImagesActivity::hasMovedOnFrom(const Shown& shown) const {
  return pictureStale_ || selectedAction_ != shown.selectedAction;
}

// Shows the frame the framebuffer holds as the base, then the same frame's two grey planes over it,
// and leaves the framebuffer holding the black and white frame again. Between its steps it looks whether
// the keys have moved on to another image or action; when they have it stops, marks the picture stale and
// asks for the next frame, which paints the whole screen anew.
void WallpaperImagesActivity::displayFrameInTrueGreysOrGiveUpWhenKeysMovedOn(const Shown& shown) {
  const auto giveUp = [this] {
    pictureOverSampleText_ = false;
    renderer.setRenderMode(GfxRenderer::BW);
    pictureStale_ = true;
    requestUpdate();
  };
  if (hasMovedOnFrom(shown)) return giveUp();
  const bool absolute = renderer.grayscaleCapabilities(HalDisplay::GrayscaleMode::Absolute).supported();
  if (absolute && !renderer.displayGrayscaleBase(HalDisplay::GrayscaleMode::Absolute)) return;
  if (!absolute) renderer.displayGrayscaleBase(HalDisplay::HALF_REFRESH);
  // With a sleep screen that draws the image over the current screen, the grey frame shows the image
  // that way. Only where the planes carry every pixel: over a black and white base the text under
  // the image could not show through what the base already painted black.
  pictureOverSampleText_ = absolute && (SETTINGS.sleepScreen == CrossPointSettings::TRANSPARENT_CUSTOM ||
                                        SETTINGS.sleepScreen == CrossPointSettings::COVER_CUSTOM_TRANSPARENT);
  for (const auto plane : {GfxRenderer::GRAYSCALE_LSB, GfxRenderer::GRAYSCALE_MSB}) {
    if (hasMovedOnFrom(shown)) return giveUp();
    renderer.clearScreen(absolute ? 0xFF : 0x00);
    renderer.setRenderMode(plane);
    drawPictureAndCaptionsAndButtonHintsAndActionRowAndKeepNewPreview(shown);
    if (plane == GfxRenderer::GRAYSCALE_LSB) {
      renderer.copyGrayscaleLsbBuffers();
    } else {
      renderer.copyGrayscaleMsbBuffers();
    }
  }
  if (hasMovedOnFrom(shown)) return giveUp();
  pictureOverSampleText_ = false;
  renderer.displayGrayBuffer();
  renderer.setRenderMode(GfxRenderer::BW);
  renderer.clearScreen();
  drawPictureAndCaptionsAndButtonHintsAndActionRowAndKeepNewPreview(shown);
  renderer.cleanupGrayscaleWithFrameBuffer();
  storeKeptPreview();
}

void WallpaperImagesActivity::drawActionRow(const Shown& shown, const int pageWidth, const int pageHeight,
                                            const int pictureAreaHeight) const {
  const int hintsHeight = UITheme::getInstance().getMetrics().buttonHintsHeight;
  // Actions for the shown image, side by side; the selected one is filled.
  const auto actions = actionsFor(shown.fixed);
  const int actionCount = static_cast<int>(actions.size());
  const int actionWidth = (pageWidth - 2 * ACTION_SIDE_MARGIN - (actionCount - 1) * ACTION_GAP) / actionCount;
  const int actionY = pictureAreaHeight + (pageHeight - pictureAreaHeight - hintsHeight - ACTION_HEIGHT) / 2;
  const int labelOffsetY = (ACTION_HEIGHT - renderer.getLineHeight(UI_10_FONT_ID)) / 2;
  for (int i = 0; i < actionCount; ++i) {
    const char* label = actions[i] == Action::MoveTo  ? tr(STR_WALLPAPER_MOVE_TO)
                        : actions[i] == Action::Fix   ? tr(STR_WALLPAPER_FIXED)
                        : actions[i] == Action::Unfix ? tr(STR_WALLPAPER_UNFIX)
                                                      : tr(STR_DELETE);
    const int x = ACTION_SIDE_MARGIN + i * (actionWidth + ACTION_GAP);
    const bool selected = i == shown.selectedAction;
    if (selected) {
      renderer.fillRect(x, actionY, actionWidth, ACTION_HEIGHT);
    } else {
      renderer.drawRect(x, actionY, actionWidth, ACTION_HEIGHT);
    }
    renderer.drawText(UI_10_FONT_ID, x + (actionWidth - renderer.getTextWidth(UI_10_FONT_ID, label)) / 2,
                      actionY + labelOffsetY, label, !selected);
  }
}

// Copies the stored preview of this image into the frame. False when there is none that matches `wanted`.
bool WallpaperImagesActivity::drawStoredPreview(const std::string& imagePath, const PreviewHeader& wanted) const {
  HalFile stored;
  const std::string storedPath = previewPathOf(imagePath);
  if (!Storage.exists(storedPath.c_str()) || !Storage.openFileForRead("WPI", storedPath, stored)) return false;
  PreviewHeader header{};
  if (stored.read(&header, sizeof(header)) != static_cast<int>(sizeof(header))) return false;
  if (memcmp(&header, &wanted, sizeof(header)) != 0) return false;
  auto bytes = makeUniqueNoThrow<uint8_t[]>(header.byteCount);
  if (!bytes) return false;
  if (stored.read(bytes.get(), header.byteCount) != static_cast<int>(header.byteCount)) return false;
  return renderer.copyBufferToRegion(header.x, header.y, header.width, header.height, bytes.get(), header.byteCount);
}

// Takes the picture out of the frame as it is now, to be stored once the frame is on the screen.
void WallpaperImagesActivity::keepPreviewOfFrame(const std::string& imagePath, const PreviewHeader& header) {
  keptPreviewBytes_ = makeUniqueNoThrow<uint8_t[]>(header.byteCount);
  if (!keptPreviewBytes_) return;
  if (!renderer.copyRegionToBuffer(header.x, header.y, header.width, header.height, keptPreviewBytes_.get(),
                                   header.byteCount)) {
    keptPreviewBytes_.reset();
    return;
  }
  keptPreviewHeader_ = header;
  keptPreviewImagePath_ = imagePath;
}

void WallpaperImagesActivity::storeKeptPreview() {
  if (!keptPreviewBytes_) return;
  const std::unique_ptr<uint8_t[]> bytes = std::move(keptPreviewBytes_);
  Storage.mkdir(PREVIEW_DIR);
  const std::string storedPath = previewPathOf(keptPreviewImagePath_);
  HalFile stored;
  if (!Storage.openFileForWrite("WPI", storedPath, stored)) return;
  const bool written =
      stored.write(reinterpret_cast<const uint8_t*>(&keptPreviewHeader_), sizeof(keptPreviewHeader_)) ==
          sizeof(keptPreviewHeader_) &&
      stored.write(bytes.get(), keptPreviewHeader_.byteCount) == keptPreviewHeader_.byteCount;
  stored.close();
  if (!written) Storage.remove(storedPath.c_str());
}

// Removes the stored previews that belong to no image in the list any more.
void WallpaperImagesActivity::removePreviewsWithoutImage() {
  // Without the list every preview would look like one that belongs to no image.
  if (listFailed_) return;
  // A few at a time, the folder closed while they are removed, until a pass finds less than its fill.
  while (true) {
    auto dir = Storage.open(PREVIEW_DIR);
    if (!dir || !dir.isDirectory()) return;
    std::string unwanted[PREVIEWS_REMOVED_PER_PASS];
    size_t unwantedCount = 0;
    char name[32];
    for (auto file = dir.openNextFile(); file && unwantedCount < PREVIEWS_REMOVED_PER_PASS; file = dir.openNextFile()) {
      if (file.isDirectory()) continue;
      file.getName(name, sizeof(name));
      uint32_t key = 0;
      if (isPreviewFileName(name, key) && images_.hasPreviewKey(key)) continue;
      unwanted[unwantedCount++] = std::string(PREVIEW_DIR) + "/" + name;
    }
    dir.close();
    size_t removedCount = 0;
    for (size_t i = 0; i < unwantedCount; ++i) {
      if (Storage.remove(unwanted[i].c_str())) removedCount++;
    }
    // A pass that removed nothing would find the same files again.
    if (unwantedCount < PREVIEWS_REMOVED_PER_PASS || removedCount == 0) return;
  }
}

void WallpaperImagesActivity::drawPictureAndCaptionsAndKeepNewPreview(const Shown& shown, const int pageWidth,
                                                                     const int pictureAreaHeight) {
  const Entry& entry = shown.entry;
  const int count = shown.count;
  const int captionHeight = renderer.getLineHeight(UI_10_FONT_ID);
  const int boxX = ARROW_COLUMN_WIDTH;
  const int boxY = PICTURE_TOP_MARGIN;
  const int boxWidth = pageWidth - 2 * ARROW_COLUMN_WIDTH;
  const int boxHeight = pictureAreaHeight - PICTURE_TOP_MARGIN - 2 * (captionHeight + CAPTION_GAP);

  // Picture, reduced to fit the box and centred in it. In black and white it is copied from the stored
  // preview when there is one; the grey planes are always painted from the image.
  HalFile file;
  bool drawn = false;
  const std::string imagePath = pathOf(entry);
  if (Storage.openFileForRead("WPI", imagePath, file)) {
    // The frame around the picture lies one pixel outside the box.
    const int previewX = boxX - 1;
    const int previewY = boxY - 1;
    const int previewWidth = boxWidth + 2;
    const int previewHeight = boxHeight + 2;
    const bool blackAndWhite = renderer.getRenderMode() == GfxRenderer::BW;
    PreviewHeader preview{};
    preview.format = PREVIEW_FORMAT;
    preview.imageSize = static_cast<uint32_t>(file.fileSize());
    preview.imageModifiedAt = file.modificationTime();
    preview.x = static_cast<int16_t>(previewX);
    preview.y = static_cast<int16_t>(previewY);
    preview.width = static_cast<int16_t>(previewWidth);
    preview.height = static_cast<int16_t>(previewHeight);
    preview.byteCount =
        static_cast<uint32_t>(renderer.getRegionByteSize(previewX, previewY, previewWidth, previewHeight));
    preview.screenInverted = SETTINGS.screenInverted;
    if (blackAndWhite && drawStoredPreview(imagePath, preview)) {
      drawn = true;
    } else {
      Bitmap bitmap(file, true);
      if (bitmap.parseHeaders() == BmpReaderError::Ok && bitmap.getWidth() > 0 && bitmap.getHeight() > 0) {
        const float scale = std::min({static_cast<float>(boxWidth) / static_cast<float>(bitmap.getWidth()),
                                      static_cast<float>(boxHeight) / static_cast<float>(bitmap.getHeight()), 1.0f});
        const int shownWidth = static_cast<int>(static_cast<float>(bitmap.getWidth()) * scale);
        const int shownHeight = static_cast<int>(static_cast<float>(bitmap.getHeight()) * scale);
        const int x = boxX + (boxWidth - shownWidth) / 2;
        const int y = boxY + (boxHeight - shownHeight) / 2;
        const bool overSampleText = pictureOverSampleText_ && !blackAndWhite;
        if (overSampleText) {
          drawSampleTextIn(renderer, tr(STR_WALLPAPER_OVERLAY_SAMPLE_TEXT), x, y, shownWidth, shownHeight);
          renderer.setTransparentTones(wallpaper_layout::load().transparentTones);
        }
        drawn = renderer.drawBitmap(bitmap, x, y, shownWidth, shownHeight, 0, 0, overSampleText, true);
        if (overSampleText) renderer.setTransparentTones(GfxRenderer::WHITE_TONE_ONLY);
        if (drawn) renderer.drawRect(x - 1, y - 1, shownWidth + 2, shownHeight + 2);
        if (drawn && blackAndWhite) keepPreviewOfFrame(imagePath, preview);
      }
    }
  }
  if (!drawn) renderer.drawCenteredText(UI_10_FONT_ID, boxY + boxHeight / 2, tr(STR_FILE_OPEN_FAILED));

  // Arrows to the neighbouring images.
  const int arrowY = boxY + boxHeight / 2 - renderer.getLineHeight(UI_12_FONT_ID) / 2;
  if (count > 1) {
    renderer.drawText(UI_12_FONT_ID, (ARROW_COLUMN_WIDTH - renderer.getTextWidth(UI_12_FONT_ID, "<")) / 2, arrowY, "<",
                      true, EpdFontFamily::BOLD);
  }
  if (count > 1) {
    renderer.drawText(UI_12_FONT_ID,
                      pageWidth - ARROW_COLUMN_WIDTH + (ARROW_COLUMN_WIDTH - renderer.getTextWidth(UI_12_FONT_ID, ">")) / 2,
                      arrowY, ">", true, EpdFontFamily::BOLD);
  }

  // Two caption lines: file name, then position and where the image stands.
  // Where the image stands, with the mark of the one shown on every sleep in front.
  const std::string state = (shown.fixed ? std::string(tr(STR_WALLPAPER_FIXED)) + "  " : std::string()) +
                            (entry.place == Place::Off  ? std::string(tr(STR_WALLPAPER_UNUSED))
                            : entry.place == Place::Slot ? slotName(entry.slotIndex)
                                                         : std::string(tr(STR_WALLPAPER_GENERAL)));
  char position[96];
  snprintf(position, sizeof(position), "%d / %d  %s", shown.index + 1, count, state.c_str());
  const int captionY = boxY + boxHeight + CAPTION_GAP;
  renderer.drawCenteredText(UI_10_FONT_ID, captionY, entry.name.c_str());
  renderer.drawCenteredText(UI_10_FONT_ID, captionY + captionHeight + CAPTION_GAP, position, true, EpdFontFamily::BOLD);
}
