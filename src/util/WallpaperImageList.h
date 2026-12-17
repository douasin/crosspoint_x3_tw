#pragma once

// The sleep images of the card as one ordered list kept in files on the card: however many images
// there are, only the one asked for is in memory. Images the server lists come first, in the
// server's order; the others follow by place (hidden rotation, rotation, each time slot, out of
// use) and then by name.
//
// Use: startBuilding(), append() each image, sortAndFinishBuilding(), then the reading members.

#include <FixedRecordCardSorter.h>
#include <HalStorage.h>

#include <cstdint>
#include <optional>
#include <string>

class WallpaperImageList {
 public:
  enum class Place : uint8_t { Rotation, RotationHidden, Slot, Off };

  struct Image {
    std::string name;
    Place place = Place::Rotation;
    // Which time slot, when place is Slot.
    int slotIndex = 0;
  };

  // The rank of an image the server does not list.
  static constexpr uint16_t NO_SERVER_RANK = 0xFFFF;

  WallpaperImageList() = default;
  ~WallpaperImageList();
  WallpaperImageList(const WallpaperImageList&) = delete;
  WallpaperImageList& operator=(const WallpaperImageList&) = delete;

  // Empties the list and removes its files. A failure here shows as a failed build.
  void closeAndRemoveFilesAndStartBuilding();
  // `serverRank` is where the server's order has the image; `previewKey` is any number of the
  // caller's that hasPreviewKey() later answers for. A failure here shows as a failed build.
  void append(const Image& image, uint16_t serverRank, uint32_t previewKey);
  // False when the list could not be built; it is then empty.
  bool sortAndFinishBuilding();
  void closeAndRemoveFiles();

  uint32_t count() const { return imageCount; }
  // False when the card could not be read. `position` must be below count().
  bool readImageAt(uint32_t position, Image& image);
  // Where the first image of that name stands; -1 when there is none.
  int positionOfName(const std::string& name);
  // True when an image was appended with this key, and when the card could not be read.
  bool hasPreviewKey(uint32_t key);

 private:
  std::optional<FixedRecordCardSorter> recordSorter;
  std::optional<FixedRecordCardSorter> keySorter;
  HalFile namesFile;
  HalFile recordsFile;
  HalFile keysFile;
  uint32_t namesSize = 0;
  uint32_t imageCount = 0;
  bool buildFailed = false;
};
