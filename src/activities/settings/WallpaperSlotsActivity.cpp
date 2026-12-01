#include "WallpaperSlotsActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>

#include <cstdio>
#include <memory>
#include <utility>
#include <vector>

#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "util/WallpaperLayout.h"

namespace fui = freeink::ui;
using wallpaper_slots::DAYS_PER_WEEK;
using wallpaper_slots::Slot;
using wallpaper_slots::SLOT_COUNT;
using wallpaper_slots::STEP_MINUTES;
using wallpaper_slots::STEPS_PER_DAY;

namespace {
enum SlotItem {
  ITEM_START = DAYS_PER_WEEK,
  ITEM_END,
};

// Monday first, matching the bit order of Slot::days.
const StrId dayNames[DAYS_PER_WEEK] = {
    StrId::STR_WALLPAPER_DAY_MON, StrId::STR_WALLPAPER_DAY_TUE, StrId::STR_WALLPAPER_DAY_WED,
    StrId::STR_WALLPAPER_DAY_THU, StrId::STR_WALLPAPER_DAY_FRI, StrId::STR_WALLPAPER_DAY_SAT,
    StrId::STR_WALLPAPER_DAY_SUN,
};
const StrId dayShortNames[DAYS_PER_WEEK] = {
    StrId::STR_WALLPAPER_DAY_SHORT_MON, StrId::STR_WALLPAPER_DAY_SHORT_TUE, StrId::STR_WALLPAPER_DAY_SHORT_WED,
    StrId::STR_WALLPAPER_DAY_SHORT_THU, StrId::STR_WALLPAPER_DAY_SHORT_FRI, StrId::STR_WALLPAPER_DAY_SHORT_SAT,
    StrId::STR_WALLPAPER_DAY_SHORT_SUN,
};

std::string timeText(const int step) {
  char text[8];
  snprintf(text, sizeof(text), "%02d:%02d", step * STEP_MINUTES / 60, step * STEP_MINUTES % 60);
  return text;
}

std::string slotName(const int index) {
  char text[32];
  snprintf(text, sizeof(text), tr(STR_WALLPAPER_SLOT_FORMAT), index + 1);
  return text;
}

// "<short day names> <start>-<end>", or the "not set" text.
std::string summaryOf(const Slot& slot) {
  if (!wallpaper_slots::isSet(slot)) return tr(STR_WALLPAPER_SLOT_UNSET);
  std::string text;
  for (int day = 0; day < DAYS_PER_WEEK; ++day) {
    if (slot.days & (1U << day)) text += I18N.get(dayShortNames[day]);
  }
  return text + " " + timeText(slot.start) + "-" + timeText(slot.end);
}

void buildList(UiAppHost::UiScreen& screen, fui::ListItem* items, const int count, const fui::ActionId action,
               const std::function<void(fui::ListProps&)>& syncViewport) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  screen.setContentMarginFromScreen(fui::Insets{static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), 0,
                                                static_cast<int16_t>(metrics.buttonHintsHeight), 0});
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));
  fui::ListProps props;
  props.items = items;
  props.count = static_cast<uint16_t>(count);
  props.action = action;
  props.inputMask = fui::InputTouch;  // physical buttons stay in loop()
  props.valueInset = 8;
  props.labelText = screen.theme().smallText;
  props.labelText.maxLines = 2;
  syncViewport(props);
  screen.list(props);
}
}  // namespace

// ---- The list of slots

WallpaperSlotsActivity::WallpaperSlotsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : UiListActivity("WallpaperSlots", renderer, mappedInput) {}

void WallpaperSlotsActivity::onEnter() {
  UiListActivity::onEnter();
  slots_ = wallpaper_slots::load();
  for (int i = 0; i < SLOT_COUNT; ++i) {
    labels_[i] = slotName(i);
    rowItems_[i].label = labels_[i].c_str();
    rowItems_[i].actionValue = static_cast<int16_t>(i);
  }
}

const char* WallpaperSlotsActivity::headerTitle() const { return tr(STR_WALLPAPER_SLOTS); }

void WallpaperSlotsActivity::activateIndex(const int index) {
  if (index < 0 || index >= SLOT_COUNT) return;
  nav.selected = index;
  app.clearTapFlash();
  auto activity = makeUniqueNoThrow<WallpaperSlotActivity>(renderer, mappedInput, index);
  if (!activity) {
    LOG_ERR("WPS", "OOM: WallpaperSlotActivity");
    return;
  }
  startActivityForResult(std::move(activity), [this](const ActivityResult&) {
    slots_ = wallpaper_slots::load();
    requestUpdate();
  });
}

void WallpaperSlotsActivity::buildScreen(UiScreen& screen) {
  for (int i = 0; i < SLOT_COUNT; ++i) {
    values_[i] = summaryOf(slots_[i]);
    rowItems_[i].value = values_[i].c_str();
  }
  buildList(screen, rowItems_, SLOT_COUNT, ACTION_ROW, [this, &screen](fui::ListProps& props) {
    syncListViewport(screen, props);
  });
}

// ---- One slot

WallpaperSlotActivity::WallpaperSlotActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                             const int slotIndex)
    : UiListActivity("WallpaperSlot", renderer, mappedInput), slotIndex_(slotIndex) {}

void WallpaperSlotActivity::onEnter() {
  UiListActivity::onEnter();
  slots_ = wallpaper_slots::load();
  title_ = slotName(slotIndex_);
  for (int day = 0; day < DAYS_PER_WEEK; ++day) rowItems_[day].label = I18N.get(dayNames[day]);
  rowItems_[ITEM_START].label = tr(STR_WALLPAPER_SLOT_START);
  rowItems_[ITEM_END].label = tr(STR_WALLPAPER_SLOT_END);
  for (int i = 0; i < ITEM_COUNT; ++i) rowItems_[i].actionValue = static_cast<int16_t>(i);
}

const char* WallpaperSlotActivity::headerTitle() const { return title_.c_str(); }

bool WallpaperSlotActivity::handleCustomInput() {
  return optionPopup.handleInput(mappedInput, [this] { requestUpdate(); });
}

void WallpaperSlotActivity::render(RenderLock&& lock) {
  if (optionPopup.processRender(renderer, mappedInput)) return;
  UiListActivity::render(std::move(lock));
}

void WallpaperSlotActivity::activateIndex(const int index) {
  if (index < 0 || index >= ITEM_COUNT || optionPopup.isActive()) return;
  nav.selected = index;
  app.clearTapFlash();
  Slot& slot = slots_[slotIndex_];
  if (index < DAYS_PER_WEEK) {
    slot.days = static_cast<uint8_t>(slot.days ^ (1U << index));
    wallpaper_slots::save(slots_);
    wallpaper_layout::markChangedNow();
    requestUpdate();
    return;
  }
  // Every step of the day, plus 24:00 for an end at midnight.
  std::vector<std::string> times;
  times.reserve(STEPS_PER_DAY + 1);
  for (int step = 0; step <= STEPS_PER_DAY; ++step) times.push_back(timeText(step));
  const bool editsStart = index == ITEM_START;
  optionPopup.show(editsStart ? StrId::STR_WALLPAPER_SLOT_START : StrId::STR_WALLPAPER_SLOT_END, std::move(times),
                   editsStart ? slot.start : slot.end, [this, editsStart](const int selected) {
                     Slot& edited = slots_[slotIndex_];
                     (editsStart ? edited.start : edited.end) = static_cast<uint8_t>(selected);
                     wallpaper_slots::save(slots_);
                     wallpaper_layout::markChangedNow();
                   });
  requestUpdate();
}

void WallpaperSlotActivity::buildScreen(UiScreen& screen) {
  const Slot& slot = slots_[slotIndex_];
  for (int day = 0; day < DAYS_PER_WEEK; ++day) GUI.setCheckboxRow(rowItems_[day], (slot.days & (1U << day)) != 0);
  startText_ = timeText(slot.start);
  endText_ = timeText(slot.end);
  rowItems_[ITEM_START].value = startText_.c_str();
  rowItems_[ITEM_END].value = endText_.c_str();
  buildList(screen, rowItems_, ITEM_COUNT, ACTION_ROW, [this, &screen](fui::ListProps& props) {
    syncListViewport(screen, props);
  });
}
