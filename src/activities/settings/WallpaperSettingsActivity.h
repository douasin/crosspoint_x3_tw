#pragma once

#include "activities/UiListActivity.h"
#include "components/OptionPopup.h"

// Everything about what the screen shows while the device is asleep, on one
// page: the source, the switches that modify it, and how a book cover is
// scaled and filtered.
class WallpaperSettingsActivity final : public UiListActivity {
 public:
  explicit WallpaperSettingsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput);

  static constexpr int ITEM_COUNT = 12;

  void onEnter() override;

 private:
  int listCount() const override { return ITEM_COUNT; }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  bool handleCustomInput() override;
  void render(RenderLock&&) override;
  const char* headerTitle() const override;

  freeink::ui::ListItem rowItems_[ITEM_COUNT]{};
  OptionPopup optionPopup;
};
