#pragma once

#include <memory>
#include <string>
#include <vector>

#include "activities/Activity.h"
#include "sync/LibrarySync.h"

// The library updater: joins Wi-Fi, shows when the device was last brought up
// to date and which books changed most recently on the server, and on request
// syncs books, reading positions and sleep images with it.
class LibrarySyncActivity final : public Activity {
 public:
  explicit LibrarySyncActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("LibrarySync", renderer, mappedInput) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool preventAutoSleep() override { return state_ == State::Loading || state_ == State::Syncing; }
  bool skipLoopDelay() override { return true; }

 private:
  enum class State { NotConfigured, WifiSelection, Loading, Ready, Syncing, Done, Failed };

  void onWifiSelectionComplete(bool connected);
  void loadStatusAndShow();
  void runSyncAndShowOutcome();
  void showFailure(std::string detail);

  State state_ = State::WifiSelection;
  std::unique_ptr<library_sync::Session> session_;
  // Which of the two addresses `session_` talks to.
  bool usesDirectAddress_ = false;
  library_sync::ServerStatus status_;
  std::vector<library_sync::LatestBook> latest_;
  library_sync::Outcome outcome_;
  std::string failureDetail_;

  // What the sync is doing right now, for the progress screen.
  library_sync::Step step_ = library_sync::Step::CheckingBooks;
  int stepDone_ = 0;
  int stepTotal_ = 0;
  // The book being worked on; empty and 0 between books.
  std::string bookTitle_;
  int bookNumber_ = 0;
  int bookCount_ = 0;
  bool cancelRequested_ = false;
  // The progress screen keeps the book's title on the display and repaints only the numbers and
  // bars around it: a title is the one text there that needs an SD-card font, and loading that
  // font takes memory the transfer needs. These say what the display holds: whether it shows the
  // progress screen's frame at all, and with which title.
  // When the progress screen was last handed new values to paint.
  unsigned long progressRepaintedAt_ = 0;
  bool progressFrameOnScreen_ = false;
  std::string titleOnScreen_;
};
