#include "InvoiceCarrierActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>

#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/Code39.h"

namespace {
// Pixel widths of the two kinds of bar and gap, and the height of the bars.
constexpr int NARROW_WIDTH = 3;
constexpr int WIDE_WIDTH = 8;
constexpr int BAR_HEIGHT = 220;
constexpr int CODE_TEXT_GAP = 24;
}  // namespace

bool InvoiceCarrierActivity::onScreen_ = false;

void InvoiceCarrierActivity::onEnter() {
  Activity::onEnter();
  onScreen_ = true;
  requestUpdate();
}

void InvoiceCarrierActivity::onExit() {
  onScreen_ = false;
  Activity::onExit();
}

void InvoiceCarrierActivity::loop() {
  using Button = MappedInputManager::Button;
  if (mappedInput.powerInvoiceCarrierClick() || mappedInput.wasReleased(Button::Back) ||
      mappedInput.wasReleased(Button::Confirm) || mappedInput.wasReleased(Button::Left) ||
      mappedInput.wasReleased(Button::Right) || mappedInput.wasReleased(Button::Up) ||
      mappedInput.wasReleased(Button::Down)) {
    finish();
  }
}

void InvoiceCarrierActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int pageWidth = renderer.getScreenWidth();
  const int pageHeight = renderer.getScreenHeight();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, tr(STR_INVOICE_CARRIER), nullptr);

  const int barcodeWidth = code39::widthOf(code_, NARROW_WIDTH, WIDE_WIDTH);
  const int barcodeTop = (pageHeight - BAR_HEIGHT) / 2;
  code39::draw(renderer, (pageWidth - barcodeWidth) / 2, barcodeTop, BAR_HEIGHT, code_, NARROW_WIDTH, WIDE_WIDTH);
  renderer.drawCenteredText(NOTOSANS_18_FONT_ID, barcodeTop + BAR_HEIGHT + CODE_TEXT_GAP, code_.c_str(), true);

  const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  // A clean refresh: leftovers of the previous screen between the bars would hinder a scanner.
  renderer.displayBuffer(HalDisplay::HALF_REFRESH);
}
