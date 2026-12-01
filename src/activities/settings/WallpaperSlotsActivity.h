#pragma once

#include <string>

#include "activities/UiListActivity.h"
#include "components/OptionPopup.h"
#include "util/WallpaperSlots.h"

// The time slots for sleep images, one row each, with the days and span of each as its value.
class WallpaperSlotsActivity final : public UiListActivity {
 public:
  explicit WallpaperSlotsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput);

  void onEnter() override;

 private:
  int listCount() const override { return wallpaper_slots::SLOT_COUNT; }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  const char* headerTitle() const override;

  wallpaper_slots::Slots slots_{};
  std::string labels_[wallpaper_slots::SLOT_COUNT];
  std::string values_[wallpaper_slots::SLOT_COUNT];
  freeink::ui::ListItem rowItems_[wallpaper_slots::SLOT_COUNT]{};
};

// One time slot: a switch per weekday, then its start and end, each picked from a list.
class WallpaperSlotActivity final : public UiListActivity {
 public:
  WallpaperSlotActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, int slotIndex);

  static constexpr int ITEM_COUNT = wallpaper_slots::DAYS_PER_WEEK + 2;

  void onEnter() override;

 private:
  int listCount() const override { return ITEM_COUNT; }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  bool handleCustomInput() override;
  void render(RenderLock&&) override;
  const char* headerTitle() const override;

  int slotIndex_;
  wallpaper_slots::Slots slots_{};
  std::string title_;
  std::string startText_;
  std::string endText_;
  freeink::ui::ListItem rowItems_[ITEM_COUNT]{};
  OptionPopup optionPopup;
};
