#include "WallpaperSettingsActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>

#include <memory>
#include <utility>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "WallpaperImagesActivity.h"
#include "WallpaperOptions.h"
#include "WallpaperSlotsActivity.h"
#include "components/UITheme.h"
#include "util/WallpaperLayout.h"

namespace fui = freeink::ui;
using wallpaper_options::Choices;
using wallpaper_options::Source;

namespace {
enum MenuItem {
  ITEM_SOURCE = 0,
  ITEM_IMAGES,
  ITEM_SLOTS,
  ITEM_SLOTS_FIRST,
  ITEM_COVER_WHEN_READING,
  ITEM_OVERLAY,
  ITEM_TRANSPARENT_WHITE,
  ITEM_TRANSPARENT_LIGHT_GRAY,
  ITEM_TRANSPARENT_DARK_GRAY,
  ITEM_KEEP_ON_TIMEOUT,
  ITEM_COVER_FIT,
  ITEM_COVER_FILTER,
};

const StrId menuNames[WallpaperSettingsActivity::ITEM_COUNT] = {
    StrId::STR_WALLPAPER_SOURCE,
    StrId::STR_WALLPAPER_IMAGES,
    StrId::STR_WALLPAPER_SLOTS,
    StrId::STR_WALLPAPER_SLOTS_FIRST,
    StrId::STR_WALLPAPER_COVER_WHEN_READING,
    StrId::STR_WALLPAPER_OVERLAY,
    StrId::STR_WALLPAPER_TRANSPARENT_WHITE,
    StrId::STR_WALLPAPER_TRANSPARENT_LIGHT_GRAY,
    StrId::STR_WALLPAPER_TRANSPARENT_DARK_GRAY,
    StrId::STR_WALLPAPER_KEEP_ON_TIMEOUT,
    StrId::STR_SLEEP_COVER_MODE,
    StrId::STR_SLEEP_COVER_FILTER,
};

// Indexed by wallpaper_options::Source.
const StrId sourceNames[static_cast<int>(Source::Count)] = {
    StrId::STR_WALLPAPER_BUILTIN_DARK, StrId::STR_WALLPAPER_BUILTIN_LIGHT, StrId::STR_WALLPAPER_IMAGE,
    StrId::STR_WALLPAPER_BOOK_COVER,   StrId::STR_WALLPAPER_BLANK,         StrId::STR_WALLPAPER_CURRENT_SCREEN,
};

const StrId coverFitNames[CrossPointSettings::SLEEP_SCREEN_COVER_MODE_COUNT] = {StrId::STR_FIT, StrId::STR_CROP};

const StrId coverFilterNames[CrossPointSettings::SLEEP_SCREEN_COVER_FILTER_COUNT] = {
    StrId::STR_NONE_OPT, StrId::STR_FILTER_CONTRAST, StrId::STR_INVERTED};

// The tone each of the switches for tones left clear stands for, or -1 for any other item.
int toneOfItem(const int index) {
  switch (index) {
    case ITEM_TRANSPARENT_WHITE:
      return wallpaper_layout::TONE_WHITE;
    case ITEM_TRANSPARENT_LIGHT_GRAY:
      return wallpaper_layout::TONE_LIGHT_GRAY;
    case ITEM_TRANSPARENT_DARK_GRAY:
      return wallpaper_layout::TONE_DARK_GRAY;
    default:
      return -1;
  }
}

// Shown in place of a switch the current source does not accept.
constexpr char NOT_APPLICABLE[] = "-";

void storeChoices(const Choices choices) {
  SETTINGS.sleepScreen = wallpaper_options::modeOf(choices);
  SETTINGS.saveToFile();
  wallpaper_layout::markChangedNow();
}
}  // namespace

WallpaperSettingsActivity::WallpaperSettingsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : UiListActivity("WallpaperSettings", renderer, mappedInput) {}

void WallpaperSettingsActivity::onEnter() {
  UiListActivity::onEnter();
  for (int i = 0; i < ITEM_COUNT; i++) {
    rowItems_[i].label = I18N.get(menuNames[i]);
    rowItems_[i].actionValue = static_cast<int16_t>(i);
  }
}

const char* WallpaperSettingsActivity::headerTitle() const { return tr(STR_WALLPAPER); }

bool WallpaperSettingsActivity::handleCustomInput() {
  return optionPopup.handleInput(mappedInput, [this] { requestUpdate(); });
}

void WallpaperSettingsActivity::render(RenderLock&& lock) {
  if (optionPopup.processRender(renderer, mappedInput)) return;
  UiListActivity::render(std::move(lock));
}

void WallpaperSettingsActivity::activateIndex(const int index) {
  if (index < 0 || index >= ITEM_COUNT || optionPopup.isActive()) return;
  nav.selected = index;
  app.clearTapFlash();
  Choices choices = wallpaper_options::choicesOf(SETTINGS.sleepScreen);
  switch (index) {
    case ITEM_SOURCE:
      optionPopup.show(StrId::STR_WALLPAPER_SOURCE, sourceNames, static_cast<int>(Source::Count),
                       static_cast<int>(choices.source), [choices](const int selected) mutable {
                         choices.source = static_cast<Source>(selected);
                         storeChoices(choices);
                       });
      break;
    case ITEM_IMAGES:
      if (auto activity = makeUniqueNoThrow<WallpaperImagesActivity>(renderer, mappedInput)) {
        startActivityForResult(std::move(activity), [this](const ActivityResult&) { requestUpdate(); });
      } else {
        LOG_ERR("WPS", "OOM: WallpaperImagesActivity");
      }
      return;
    case ITEM_SLOTS:
      if (auto activity = makeUniqueNoThrow<WallpaperSlotsActivity>(renderer, mappedInput)) {
        startActivityForResult(std::move(activity), [this](const ActivityResult&) { requestUpdate(); });
      } else {
        LOG_ERR("WPS", "OOM: WallpaperSlotsActivity");
      }
      return;
    case ITEM_SLOTS_FIRST:
      wallpaper_layout::setTimeSlotsBeforeFixedImageAndMarkChangedNow(!wallpaper_layout::isTimeSlotsBeforeFixedImage());
      break;
    case ITEM_COVER_WHEN_READING:
      if (!wallpaper_options::canShowCoverWhenReading(choices.source)) return;
      choices.coverWhenReading = !choices.coverWhenReading;
      storeChoices(choices);
      break;
    case ITEM_OVERLAY:
      if (!wallpaper_options::canOverlay(choices.source)) return;
      choices.overlay = !choices.overlay;
      storeChoices(choices);
      break;
    case ITEM_TRANSPARENT_WHITE:
    case ITEM_TRANSPARENT_LIGHT_GRAY:
    case ITEM_TRANSPARENT_DARK_GRAY:
      // Only an image drawn over the current screen leaves tones clear.
      if (!choices.overlay) return;
      wallpaper_layout::setToneTransparentAndMarkChangedNow(toneOfItem(index),
                                                            !wallpaper_layout::isToneTransparent(toneOfItem(index)));
      break;
    case ITEM_KEEP_ON_TIMEOUT:
      // With the current screen as the source every sleep already keeps it.
      if (choices.source == Source::CurrentScreen) return;
      SETTINGS.quickResumeSleepScreen =
          SETTINGS.quickResumeSleepScreen == CrossPointSettings::QUICK_RESUME_AFTER_TIMEOUT
              ? CrossPointSettings::QUICK_RESUME_NEVER
              : CrossPointSettings::QUICK_RESUME_AFTER_TIMEOUT;
      SETTINGS.saveToFile();
      break;
    case ITEM_COVER_FIT:
      SETTINGS.sleepScreenCoverMode =
          (SETTINGS.sleepScreenCoverMode + 1) % CrossPointSettings::SLEEP_SCREEN_COVER_MODE_COUNT;
      SETTINGS.saveToFile();
      break;
    case ITEM_COVER_FILTER:
      optionPopup.show(StrId::STR_SLEEP_COVER_FILTER, coverFilterNames,
                       CrossPointSettings::SLEEP_SCREEN_COVER_FILTER_COUNT,
                       SETTINGS.sleepScreenCoverFilter < CrossPointSettings::SLEEP_SCREEN_COVER_FILTER_COUNT
                           ? SETTINGS.sleepScreenCoverFilter
                           : 0,
                       [](const int selected) {
                         SETTINGS.sleepScreenCoverFilter = static_cast<uint8_t>(selected);
                         SETTINGS.saveToFile();
                       });
      break;
    default:
      return;
  }
  requestUpdate();
}

void WallpaperSettingsActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  screen.setContentMarginFromScreen(fui::Insets{static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), 0,
                                                static_cast<int16_t>(metrics.buttonHintsHeight), 0});
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));

  const Choices choices = wallpaper_options::choicesOf(SETTINGS.sleepScreen);
  const auto setSwitchRow = [this](const int index, const bool accepted, const bool on) {
    if (accepted) {
      GUI.setCheckboxRow(rowItems_[index], on);
      return;
    }
    rowItems_[index].toggle = false;
    rowItems_[index].value = NOT_APPLICABLE;
  };

  rowItems_[ITEM_SOURCE].value = I18N.get(sourceNames[static_cast<int>(choices.source)]);
  GUI.setCheckboxRow(rowItems_[ITEM_SLOTS_FIRST], wallpaper_layout::isTimeSlotsBeforeFixedImage());
  setSwitchRow(ITEM_COVER_WHEN_READING, wallpaper_options::canShowCoverWhenReading(choices.source),
               choices.coverWhenReading);
  setSwitchRow(ITEM_OVERLAY, wallpaper_options::canOverlay(choices.source), choices.overlay);
  for (const int item : {ITEM_TRANSPARENT_WHITE, ITEM_TRANSPARENT_LIGHT_GRAY, ITEM_TRANSPARENT_DARK_GRAY}) {
    setSwitchRow(item, choices.overlay, wallpaper_layout::isToneTransparent(toneOfItem(item)));
  }
  setSwitchRow(ITEM_KEEP_ON_TIMEOUT, choices.source != Source::CurrentScreen,
               SETTINGS.quickResumeSleepScreen == CrossPointSettings::QUICK_RESUME_AFTER_TIMEOUT);
  const uint8_t coverFit = SETTINGS.sleepScreenCoverMode < CrossPointSettings::SLEEP_SCREEN_COVER_MODE_COUNT
                               ? SETTINGS.sleepScreenCoverMode
                               : uint8_t{0};
  rowItems_[ITEM_COVER_FIT].value = I18N.get(coverFitNames[coverFit]);
  const uint8_t coverFilter = SETTINGS.sleepScreenCoverFilter < CrossPointSettings::SLEEP_SCREEN_COVER_FILTER_COUNT
                                  ? SETTINGS.sleepScreenCoverFilter
                                  : uint8_t{0};
  rowItems_[ITEM_COVER_FILTER].value = I18N.get(coverFilterNames[coverFilter]);

  fui::ListProps props;
  props.items = rowItems_;
  props.count = ITEM_COUNT;
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch;  // physical buttons stay in loop()
  props.valueInset = 8;
  props.labelText = screen.theme().smallText;
  props.labelText.maxLines = 2;
  syncListViewport(screen, props);
  screen.list(props);
}
