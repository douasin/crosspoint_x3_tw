#include "LibrarySyncActivity.h"

#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <I18n.h>
#include <Logging.h>
#include <WiFi.h>

#include <cstdio>
#include <utility>

#include "MappedInputManager.h"
#include "SdCardFontSystem.h"
#include "SilentRestart.h"
#include "WifiSelectionActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "sync/LibrarySyncStore.h"

namespace {
constexpr int MAX_LATEST_SHOWN = 8;
constexpr int LINE_GAP = 6;

const char* stepText(const library_sync::Step step) {
  switch (step) {
    case library_sync::Step::ReportingReadingTime:
      return tr(STR_LIBRARY_SYNC_STEP_READING_TIME);
    case library_sync::Step::ReportingPositions:
      return tr(STR_LIBRARY_SYNC_STEP_POSITIONS);
    case library_sync::Step::FetchingBooks:
      return tr(STR_LIBRARY_SYNC_STEP_BOOKS);
    case library_sync::Step::FetchingWallpapers:
      return tr(STR_LIBRARY_SYNC_STEP_WALLPAPERS);
    case library_sync::Step::FetchingFontSupplements:
      return tr(STR_LIBRARY_SYNC_STEP_FONT_SUPPLEMENTS);
    default:
      return tr(STR_LIBRARY_SYNC_STEP_CHECKING);
  }
}

// While only the numbers of the progress screen move, it is repainted at most this often: the sync
// waits for a repaint in progress before it can hand over the next numbers.
constexpr unsigned long NUMBERS_REPAINT_INTERVAL_MS = 1000;

// "2026-11-27T12:05:00" as "2026-11-27 12:05"; anything else unchanged.
std::string shortTime(const std::string& stamp) {
  if (stamp.size() < 16 || stamp[10] != 'T') return stamp;
  return stamp.substr(0, 10) + " " + stamp.substr(11, 5);
}
}  // namespace

void LibrarySyncActivity::onEnter() {
  Activity::onEnter();
  auto& store = LIBRARY_SYNC;
  store.loadFromFile();
  store.importAddressFromSdRootAndSave();
  if (store.url.empty()) {
    state_ = State::NotConfigured;
    requestUpdate(true);
    return;
  }
  // Wi-Fi and the encrypted connection need the memory the SD-font caches hold; they are rebuilt on demand.
  if (auto* fontCaches = renderer.getFontCacheManager()) {
    RenderLock lock(*this);
    fontCaches->releaseSdFontCaches();
    // The reading fonts and their supplements too: this screen draws no book text, and the device
    // restarts when it is left, which loads them again.
    sdFontSystem.unloadReadingFontsAndTheirSupplements(renderer);
    LOG_DBG("LSYNC", "Free heap after SD font cache and reading font release: %d bytes", ESP.getFreeHeap());
  }
  WiFi.mode(WIFI_STA);
  state_ = State::WifiSelection;
  startActivityForResult(std::make_unique<WifiSelectionActivity>(renderer, mappedInput),
                         [this](const ActivityResult& result) { onWifiSelectionComplete(!result.isCancelled); });
}

void LibrarySyncActivity::onExit() {
  Activity::onExit();
  session_.reset();
  // A Wi-Fi session leaves the heap fragmented; start over on a clean one.
  if (WiFi.getMode() != WIFI_MODE_NULL) {
    WiFi.disconnect(false);
    delay(30);
    silentRestart();
  }
}

void LibrarySyncActivity::showFailure(std::string detail) {
  {
    RenderLock lock(*this);
    failureDetail_ = std::move(detail);
    state_ = State::Failed;
  }
  requestUpdate(true);
}

void LibrarySyncActivity::onWifiSelectionComplete(const bool connected) {
  if (!connected) {
    finish();
    return;
  }
  // Keep the station fully awake for the whole sync: modem sleep can stall a transfer for seconds.
  // Wi-Fi is torn down when this activity exits.
  WiFi.setSleep(false);
  {
    RenderLock lock(*this);
    state_ = State::Loading;
  }
  requestUpdateAndWait();
  loadStatusAndShow();
}

void LibrarySyncActivity::loadStatusAndShow() {
  if (!library_sync::hasMemoryForConnection()) {
    showFailure(tr(STR_LIBRARY_SYNC_LOW_MEMORY));
    return;
  }
  // The direct address first when there is one; the other when that one does not answer.
  std::string error;
  usesDirectAddress_ = false;
  if (!LIBRARY_SYNC.directUrl.empty()) {
    session_ = std::make_unique<library_sync::Session>(LIBRARY_SYNC.directUrl);
    usesDirectAddress_ = session_->fetchStatusAndLatestBooks(status_, latest_, error);
    if (!usesDirectAddress_) LOG_DBG("LSYNC", "Direct address did not answer: %s", error.c_str());
  }
  if (!usesDirectAddress_) {
    session_ = std::make_unique<library_sync::Session>(LIBRARY_SYNC.url);
    if (!session_->fetchStatusAndLatestBooks(status_, latest_, error)) {
      showFailure(std::move(error));
      return;
    }
  }
  {
    RenderLock lock(*this);
    state_ = State::Ready;
  }
  requestUpdate(true);
}

void LibrarySyncActivity::runSyncAndShowOutcome() {
  {
    RenderLock lock(*this);
    state_ = State::Syncing;
    step_ = library_sync::Step::CheckingBooks;
    stepDone_ = 0;
    stepTotal_ = 0;
    bookTitle_.clear();
    bookNumber_ = 0;
    bookCount_ = 0;
    cancelRequested_ = false;
  }
  requestUpdateAndWait();

  const auto outcome = session_->syncAndSaveState(
      status_, [this](const library_sync::Progress& progress) {
        // The loop is blocked for the whole sync, so input is read here. This runs many times a
        // second; the screen is repainted only when what it shows has changed.
        mappedInput.update(true);
        if (mappedInput.isPressed(MappedInputManager::Button::Back) ||
            mappedInput.wasPressed(MappedInputManager::Button::Back)) {
          cancelRequested_ = true;
        }
        // Only this task writes these, so they can be compared without the render lock.
        const bool stepOrTitleChanged = step_ != progress.step || bookTitle_ != progress.bookTitle;
        const bool numbersChanged = stepDone_ != progress.done || stepTotal_ != progress.total ||
                                    bookNumber_ != progress.bookNumber || bookCount_ != progress.bookCount;
        if (stepOrTitleChanged || (numbersChanged && millis() - progressRepaintedAt_ >= NUMBERS_REPAINT_INTERVAL_MS)) {
          progressRepaintedAt_ = millis();
          {
            RenderLock lock(*this);
            step_ = progress.step;
            stepDone_ = progress.done;
            stepTotal_ = progress.total;
            bookTitle_ = progress.bookTitle;
            bookNumber_ = progress.bookNumber;
            bookCount_ = progress.bookCount;
          }
          requestUpdate(true);
        }
        return !cancelRequested_;
      });

  {
    RenderLock lock(*this);
    outcome_ = outcome;
    state_ = outcome.error.empty() ? State::Done : State::Failed;
    failureDetail_ = outcome.error;
  }
  requestUpdate(true);
}

void LibrarySyncActivity::loop() {
  Activity::loop();
  if (state_ == State::WifiSelection) return;
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    finish();
    return;
  }
  if (state_ == State::Ready && mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    runSyncAndShowOutcome();
  }
}

void LibrarySyncActivity::render(RenderLock&&) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int pageWidth = renderer.getScreenWidth();
  const int pageHeight = renderer.getScreenHeight();
  const int lineHeight = renderer.getLineHeight(UI_10_FONT_ID);
  const int left = metrics.contentSidePadding;
  const int middle = (pageHeight - lineHeight) / 2;

  // The progress screen with the same title as the one on the display: everything but the numbers
  // and bars stays as it is.
  const bool sameProgressFrame = state_ == State::Syncing && progressFrameOnScreen_ && titleOnScreen_ == bookTitle_;
  if (!sameProgressFrame) {
    renderer.clearScreen();
    GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, tr(STR_LIBRARY_SYNC));
  }

  const char* confirmLabel = "";
  if (state_ == State::NotConfigured) {
    const Rect bounds{left, middle - lineHeight, pageWidth - 2 * left, pageHeight - middle};
    UITheme::drawCenteredWrappedText(renderer, bounds, UI_10_FONT_ID, tr(STR_LIBRARY_SYNC_NOT_CONFIGURED), 4, true,
                                     EpdFontFamily::REGULAR, UITheme::TextVerticalAlignment::TOP);
  } else if (state_ == State::Loading || state_ == State::WifiSelection) {
    renderer.drawCenteredText(UI_10_FONT_ID, middle, tr(STR_LIBRARY_SYNC_CONNECTING));
  } else if (state_ == State::Ready || state_ == State::Done) {
    int y = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing * 2;
    const auto drawLine = [&](const std::string& text, const EpdFontFamily::Style style = EpdFontFamily::REGULAR) {
      renderer.drawText(UI_10_FONT_ID, left, y, text.c_str(), true, style);
      y += lineHeight + LINE_GAP;
    };
    const std::string& lastSyncAt = LIBRARY_SYNC.lastSyncAt;
    drawLine(std::string(tr(STR_LIBRARY_SYNC_LAST_SYNC)) + "  " +
             (lastSyncAt.empty() ? tr(STR_LIBRARY_SYNC_NEVER) : lastSyncAt.c_str()));
    drawLine(std::string(tr(STR_LIBRARY_SYNC_SHELF_CHANGED)) + "  " + shortTime(status_.changedAt));
    drawLine(std::string(tr(STR_LIBRARY_SYNC_ROUTE)) + "  " +
             (usesDirectAddress_ ? tr(STR_LIBRARY_SYNC_ROUTE_DIRECT) : tr(STR_LIBRARY_SYNC_ROUTE_RELAY)));
    if (state_ == State::Done) {
      char summary[96];
      snprintf(summary, sizeof(summary), tr(STR_LIBRARY_SYNC_SUMMARY_FORMAT), outcome_.booksFetched,
               outcome_.booksDeleted, outcome_.positionsReported + outcome_.positionsRestored,
               outcome_.wallpapersFetched + outcome_.wallpapersDeleted);
      y += LINE_GAP;
      drawLine(outcome_.cancelled ? tr(STR_LIBRARY_SYNC_STOPPED) : tr(STR_LIBRARY_SYNC_DONE), EpdFontFamily::BOLD);
      drawLine(summary);
      if (outcome_.readingStretchesNotCounted > 0) {
        char notCounted[96];
        snprintf(notCounted, sizeof(notCounted), tr(STR_LIBRARY_SYNC_READING_TIME_NOT_COUNTED_FORMAT),
                 outcome_.readingStretchesNotCounted);
        drawLine(notCounted);
      }
    } else {
      const bool upToDate = status_.shelfVersion == LIBRARY_SYNC.shelfVersion &&
                            status_.wallpapersVersion == LIBRARY_SYNC.wallpapersVersion;
      drawLine(upToDate ? tr(STR_LIBRARY_SYNC_UP_TO_DATE) : tr(STR_LIBRARY_SYNC_HAS_CHANGES), EpdFontFamily::BOLD);
      confirmLabel = tr(STR_LIBRARY_SYNC_START);
    }
    y += metrics.verticalSpacing;
    drawLine(tr(STR_LIBRARY_SYNC_LATEST), EpdFontFamily::BOLD);
    int shown = 0;
    for (const auto& book : latest_) {
      if (shown++ >= MAX_LATEST_SHOWN) break;
      // Month-day of the change, then as much of the title as fits the width.
      const std::string day = book.changedAt.size() >= 10 ? book.changedAt.substr(5, 5) : book.changedAt;
      const int dayWidth = renderer.getTextWidth(UI_10_FONT_ID, "00-00  ");
      renderer.drawText(UI_10_FONT_ID, left, y, day.c_str());
      const std::string title =
          renderer.truncatedText(UI_10_FONT_ID, book.title.c_str(), pageWidth - 2 * left - dayWidth);
      renderer.drawText(UI_10_FONT_ID, left + dayWidth, y, title.c_str());
      y += lineHeight + LINE_GAP;
    }
  } else if (state_ == State::Syncing) {
    char counter[48];
    snprintf(counter, sizeof(counter),
             step_ == library_sync::Step::FetchingBooks ? tr(STR_LIBRARY_SYNC_FILE_PLACE_FORMAT) : "%d / %d",
             stepTotal_ > 0 ? stepDone_ + 1 : 0, stepTotal_);
    // Top down, each at a fixed place whether or not it has something to show: the step; the current
    // book's title; its place among the books; the step's bar and count.
    const Rect barShape{left, 0, pageWidth - 2 * left, metrics.progressBarHeight};
    // The theme draws a percentage under each bar; leave it a line.
    const int belowBar = metrics.progressBarHeight + metrics.verticalSpacing + lineHeight;
    const int stepY = pageHeight / 5;
    const int titleY = stepY + lineHeight + metrics.verticalSpacing * 2;
    const int placeY = titleY + lineHeight + LINE_GAP;
    const int stepBarY = placeY + lineHeight + LINE_GAP;
    const int counterY = stepBarY + belowBar;
    const int bottomY = counterY + lineHeight + LINE_GAP;
    if (sameProgressFrame) {
      // Wipe what is above and what is below the title; the title's own line is left alone.
      renderer.fillRect(0, stepY, pageWidth, titleY - stepY, false);
      renderer.fillRect(0, placeY, pageWidth, bottomY - placeY, false);
    } else if (!bookTitle_.empty()) {
      const std::string title = renderer.truncatedText(UI_10_FONT_ID, bookTitle_.c_str(), pageWidth - 2 * left);
      renderer.drawCenteredText(UI_10_FONT_ID, titleY, title.c_str());
    }
    renderer.drawCenteredText(UI_10_FONT_ID, stepY, stepText(step_), true, EpdFontFamily::BOLD);
    if (bookCount_ > 0) {
      char place[64];
      snprintf(place, sizeof(place), tr(STR_LIBRARY_SYNC_BOOK_PLACE_FORMAT), bookNumber_, bookCount_);
      renderer.drawCenteredText(UI_10_FONT_ID, placeY, place);
    }
    GUI.drawProgressBar(renderer, Rect{barShape.x, stepBarY, barShape.width, barShape.height}, stepDone_,
                        stepTotal_ > 0 ? stepTotal_ : 1);
    renderer.drawCenteredText(UI_10_FONT_ID, counterY, counter);
  } else if (state_ == State::Failed) {
    renderer.drawCenteredText(UI_10_FONT_ID, middle - lineHeight - LINE_GAP, tr(STR_LIBRARY_SYNC_FAILED), true,
                              EpdFontFamily::BOLD);
    const std::string detail = renderer.truncatedText(UI_10_FONT_ID, failureDetail_.c_str(), pageWidth - 2 * left);
    renderer.drawCenteredText(UI_10_FONT_ID, middle, detail.c_str());
  }

  if (!sameProgressFrame) {
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), confirmLabel, "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  }
  renderer.displayBuffer(HalDisplay::FAST_REFRESH);

  progressFrameOnScreen_ = state_ == State::Syncing;
  if (state_ == State::Syncing && !sameProgressFrame) {
    titleOnScreen_ = bookTitle_;
    // The title was the last text of this screen that needs an SD-card font until the next book.
    // Give back everything that font loaded, its table of character widths included, so the
    // transfer has the memory.
    if (auto* fontCaches = renderer.getFontCacheManager()) fontCaches->releaseSdFontCaches();
  }
}
