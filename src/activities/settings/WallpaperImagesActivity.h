#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "activities/Activity.h"
#include "components/OptionPopup.h"
#include "util/WallpaperImageList.h"

// The custom sleep images on the SD card, one at a time: a reduced picture in
// the upper part of the screen with arrows to the neighbouring images, and a
// row of actions for the shown image underneath. Where an image is used is
// which folder it lives in: the general rotation, one time slot, or a folder
// the sleep screen does not read. One image can be chosen to be shown on every
// sleep; that choice is kept as the image's path (see FixedSleepImage.h) and
// leaves the image where it is.
class WallpaperImagesActivity final : public Activity {
 public:
  explicit WallpaperImagesActivity(GfxRenderer& renderer, MappedInputManager& mappedInput);

  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  using Place = WallpaperImageList::Place;
  using Entry = WallpaperImageList::Image;
  enum class Action : uint8_t { MoveTo, Fix, Unfix, Delete };

  void loadEntries();
  void appendImagesIn(const char* dirPath, Place place, int slotIndex = 0);
  void showMoveTargets(const Entry& entry);
  std::string pathOf(const Entry& entry) const;
  bool isFixed(const Entry& entry) const;
  static std::vector<Action> actionsFor(bool fixed);
  void runAction(Action action);
  void moveEntryAndReload(const Entry& entry, const char* targetDir);
  void setFixedImagePathAndReload(const std::string& imagePath);
  void confirmAndDeleteEntry(const Entry& entry);
  void showEntryNamed(const std::string& name);
  void setShownIndexAndReadShownEntry(int index);
  // What one frame shows, taken once when the frame starts: the keys keep moving the members while it is painted.
  struct Shown {
    Entry entry;
    int index;
    int count;
    int selectedAction;
    // Whether this is the image chosen to be shown on every sleep.
    bool fixed;
  };

  // What identifies one stored preview: the image file as it was, where the preview sits on the screen and
  // how the screen was set. A stored preview is used only when all of it matches.
  struct PreviewHeader {
    uint32_t format;
    uint32_t imageSize;
    uint32_t imageModifiedAt;
    int16_t x;
    int16_t y;
    int16_t width;
    int16_t height;
    uint32_t byteCount;
    uint8_t screenInverted;
    uint8_t unused[3];
  };

  void drawPictureAndCaptionsAndKeepNewPreview(const Shown& shown, int pageWidth, int pictureAreaHeight);
  void drawActionRow(const Shown& shown, int pageWidth, int pageHeight, int pictureAreaHeight) const;
  void drawPictureAndCaptionsAndButtonHintsAndActionRowAndKeepNewPreview(const Shown& shown);
  bool drawStoredPreview(const std::string& imagePath, const PreviewHeader& wanted) const;
  void keepPreviewOfFrame(const std::string& imagePath, const PreviewHeader& header);
  void storeKeptPreview();
  void removePreviewsWithoutImage();
  bool hasMovedOnFrom(const Shown& shown) const;
  void displayFrameInTrueGreysOrGiveUpWhenKeysMovedOn(const Shown& shown);

  // Every image, on the card; read only by the main loop.
  WallpaperImageList images_;
  int entryCount_ = 0;
  // Set when the list could not be built; it is then empty.
  bool listFailed_ = false;
  // The image at shownIndex_. The main loop changes the two together and a frame takes them together,
  // both while holding shownEntryMutex_.
  Entry shownEntry_;
  std::mutex shownEntryMutex_;
  // Path of the image chosen to be shown on every sleep; empty when none is.
  std::string fixedPath_;
  int shownIndex_ = 0;
  int selectedAction_ = 0;
  // False while the frame still holds the picture and captions of the shown image, so only the action row
  // needs repainting. A frame takes it (and clears it) when it starts, so a key pressed while that frame is
  // painted sets it again for the next one.
  std::atomic<bool> pictureStale_{true};
  // While the grey planes are painted: the picture is drawn the way a sleep draws it over the
  // current screen, here over lines of sample text, the tones of the layout left clear.
  bool pictureOverSampleText_ = false;
  // The picture is first painted quickly, in black and white. Once the same image has stayed on the
  // screen for a while it is shown again in the display's true greys. When the quick picture went up,
  // whether the true greys have been asked for, and whether the screen already shows them.
  unsigned long picturePaintedAt_ = 0;
  bool trueGreysDue_ = false;
  bool trueGreysOnScreen_ = false;
  // The black and white picture as just painted, kept until the frame is on the screen and then stored on
  // the card, so the next visit to this image copies it back instead of reading and scaling the image.
  std::unique_ptr<uint8_t[]> keptPreviewBytes_;
  PreviewHeader keptPreviewHeader_{};
  std::string keptPreviewImagePath_;
  OptionPopup optionPopup;
};
