#pragma once

#include <string>

#include "activities/Activity.h"

// Full-screen barcode of the invoice carrier code, for a shop's scanner. Any key closes it.
class InvoiceCarrierActivity final : public Activity {
 public:
  InvoiceCarrierActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string code)
      : Activity("InvoiceCarrier", renderer, mappedInput), code_(std::move(code)) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;

  // True while this screen is the one being shown.
  static bool isOnScreen() { return onScreen_; }

 private:
  std::string code_;
  static bool onScreen_;
};
