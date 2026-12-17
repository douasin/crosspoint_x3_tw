#include "LibraryListActivity.h"

#include <BoardConfig.h>
#include <FixedRecordCardSorter.h>
#include <FontCacheManager.h>
#include <FreeInkUIIcon.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <I18n.h>
#include <LibraryBuilder.h>
#include <LibraryText.h>
#include <Logging.h>
#include <Memory.h>
#include <Utf8.h>

#include <algorithm>
#include <cstdio>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "RecentBooksStore.h"
#include "activities/util/ConfirmationActivity.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "components/UIScale.h"
#include "components/UITheme.h"
#include "components/icons/headerIcons.h"
#include "components/icons/listIcons.h"
#include "components/icons/search32.h"
#include "fontIds.h"
#include "util/BookCacheUtils.h"

namespace fui = freeink::ui;

namespace {
constexpr int SIDE_PADDING = 12;
// How long the message that the library could not be rebuilt stays up.
constexpr unsigned long REBUILD_FAILED_MESSAGE_MS = 2500;

// Side clearance for the footer text in the panel's bottom corners.
int bottomCornerClearance() {
  const auto& board = BoardConfig::ACTIVE;
  return board.bottomCornerRadius != 0 ? board.bottomCornerRadius : board.cornerRadius;
}

constexpr unsigned long LONG_PRESS_MS = 1000;

constexpr int BOOKS_TAB = 0;
constexpr int RECENT_TAB = 1;
constexpr int TITLE_TAB = 2;
constexpr int AUTHOR_TAB = 3;
constexpr int TAB_SLOTS = AUTHOR_TAB + 1;

constexpr bool isDescending(const library::SortOrder order) {
  return order == library::SortOrder::RecentDesc || order == library::SortOrder::TitleDesc ||
         order == library::SortOrder::AuthorDesc;
}

constexpr bool isRecentSort(const library::SortOrder order) {
  return order == library::SortOrder::RecentAsc || order == library::SortOrder::RecentDesc;
}

constexpr bool isAuthorSort(const library::SortOrder order) {
  return order == library::SortOrder::AuthorAsc || order == library::SortOrder::AuthorDesc;
}

constexpr library::SortOrder orderForTab(const int tab, const uint8_t descendingTabs) {
  const bool descending = (descendingTabs & (1u << tab)) != 0;
  if (tab == TITLE_TAB) return descending ? library::SortOrder::TitleDesc : library::SortOrder::TitleAsc;
  if (tab == AUTHOR_TAB) return descending ? library::SortOrder::AuthorDesc : library::SortOrder::AuthorAsc;
  return descending ? library::SortOrder::RecentDesc : library::SortOrder::RecentAsc;
}

const char* tabLabelFor(const int tab) {
  if (tab == TITLE_TAB) return tr(STR_LIBRARY_TAB_TITLE);
  if (tab == AUTHOR_TAB) return tr(STR_LIBRARY_TAB_AUTHOR);
  if (tab == BOOKS_TAB) return tr(STR_LIBRARY_TAB_BOOKS);
  return tr(STR_LIBRARY_TAB_RECENT);
}

// Where the rows of the pinned books are kept while they are sorted.
constexpr char PINNED_ROWS_SORTED_PATH[] = "/.crosspoint/library.pinned.sorted";
constexpr char PINNED_ROWS_RUNS_PATH[] = "/.crosspoint/library.pinned.runs";
// As many books as the index looks up in one reading.
constexpr int PINNED_BOOKS_PER_PASS = static_cast<int>(library::LibraryIndexFile::MAX_IDENTITY_LOOKUPS);

bool isRowBefore(const void* a, const void* b) {
  return *static_cast<const uint16_t*>(a) < *static_cast<const uint16_t*>(b);
}

}  // namespace

LibraryListActivity::LibraryListActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : UiTabListActivity("Library", renderer, mappedInput, true) {
  // A few short tab labels: a full-slot pill would stretch across its share of
  // the screen, so cap it at the label plus padding (slots stay put).
  tabPillMaxPad = 16;
}

void LibraryListActivity::onEnter() {
  // One lock across the base lifecycle AND the data phase: the base onEnter
  // schedules a paint, and the render task must not read the index or the
  // filter before they are in place. The rebuild also needs the lock: the
  // render task's SD-loaded fonts read glyph data at draw time, and the walk
  // needs the card to itself.
  RenderLock lock(*this);
  UiTabListActivity::onEnter();
  app.on(ACTION_SEARCH, &LibraryListActivity::searchActionTrampoline, this);
  app.on(ACTION_REBUILD, &LibraryListActivity::rebuildActionTrampoline, this);
  app.on(ACTION_BACK, &LibraryListActivity::backActionTrampoline, this);

  // Recent is backed by the resident store. Prune before opening the index so
  // its persistence write never overlaps the long-lived index reader.
  RECENT_BOOKS.pruneMissing();

  // Rebuild when the index is missing, invalid, or was built with the other
  // metadata mode. Otherwise entering the screen stays instant.
  const bool readMetadata = SETTINGS.libraryUseMetadata != 0;
  const bool rebuildNeeded = library::isLibraryIndexDirty() || !index.open(library::libraryIndexPath()) ||
                             index.header().metadataEnabled != readMetadata;
  if (rebuildNeeded) {
    index.close();
    GUI.drawPopup(renderer, tr(STR_LIBRARY_REBUILDING));
    if (!rebuildIndex()) {
      // The list that follows is the previous index: say so, or the books that were added look lost.
      // The mark that asks for a rebuild stays, so the next entry tries again.
      GUI.drawPopup(renderer, tr(STR_LIBRARY_REBUILD_FAILED));
      delay(REBUILD_FAILED_MESSAGE_MS);
    }
    if (!index.open(library::libraryIndexPath())) LOG_ERR("LIB", "cannot open library index");
  }
  degraded = index.isOpen() && index.ranksDegraded();
  if (index.isOpen() && index.dedupDegraded()) {
    LOG_ERR("LIB", "index was built without duplicate detection");
  }
  resolvePinned();
  if (isShelfShown()) loadShelfAndResetList();

  // Entered while Confirm was still held (typical when launched from the home
  // menu): ignore its release, or we would open whatever sits at row 0.
  lockNextConfirmRelease = mappedInput.isPressed(MappedInputManager::Button::Confirm);
  requestUpdate(true);
}

void LibraryListActivity::onExit() {
  index.close();
  Activity::onExit();
}

bool LibraryListActivity::rebuildIndex() {
  library::BuildStats stats;
  bool ok = false;
  {
    // Reading a new book's title unpacks parts of the book, which takes over 40 KB. Nothing is drawn
    // during the build, so the frame buffer's memory is lent for it. The screen has to be drawn
    // again in full afterwards.
    GfxRenderer::FrameBufferLoan loan(renderer);
    ok = library::buildLibraryIndex("/", stats, SETTINGS.libraryUseMetadata != 0);
  }
  if (!ok) {
    LOG_ERR("LIB", "index build failed");
    return false;
  }
  LOG_INF("LIB", "reconciled: %u unchanged, %u added, %u renamed, %u removed, %u enriched (%u dup, %u unreadable)",
          static_cast<unsigned>(stats.unchanged), static_cast<unsigned>(stats.added),
          static_cast<unsigned>(stats.renamed), static_cast<unsigned>(stats.removed),
          static_cast<unsigned>(stats.enriched), static_cast<unsigned>(stats.duplicatesDropped),
          static_cast<unsigned>(stats.unreadableSkipped));
  if (stats.dedupDegraded) LOG_ERR("LIB", "rebuild completed without duplicate detection");
  return true;
}

void LibraryListActivity::swallowHeldReleases() {
  lockNextConfirmRelease = mappedInput.isPressed(MappedInputManager::Button::Confirm);
  lockNextBackRelease = mappedInput.isPressed(MappedInputManager::Button::Back);
}

int LibraryListActivity::selectedEntry() const {
  const int entry = ringPos() - 1;
  return entry < 0 ? 0 : entry;
}

// The pinned overlay applies only to the shelf that reads as "what am I up
// to": the unfiltered Recent sort, newest first. A search result is a flat
// list the reader narrowed down on purpose, and the ascending toggle asks for
// oldest-first, which pinned fresh reads would contradict.
int LibraryListActivity::pinnedCount() const {
  if (openedOnly()) return pinnedTotal;
  if (activeTabIndex != RECENT_TAB || !query.empty() || !isDescending(sortOrder)) return 0;
  return pinnedTotal;
}

// With the setting on, the unfiltered Recent tab is the store alone, in either
// direction. Search still covers the whole index.
bool LibraryListActivity::openedOnly() const {
  return SETTINGS.libraryRecentOpenedOnly != 0 && activeTabIndex == RECENT_TAB && query.empty();
}

// Store book behind a pinned entry; the ascending toggle reads the store backwards.
bool LibraryListActivity::readStoreBook(const int entry, RecentBook& out) const {
  if (entry < 0 || entry >= pinnedTotal) return false;
  return RECENT_BOOKS.readBookAt(isDescending(sortOrder) ? entry : pinnedTotal - 1 - entry, out);
}

void LibraryListActivity::resolvePinned() {
  forgetKeptRows();
  pinnedTotal = RECENT_BOOKS.getCount();
  pinnedRowsAscending.clear();
  if (pinnedTotal > 0 && index.isOpen() && !writePinnedRowsAscending()) {
    // Without the match the overlay would duplicate every pinned book that is
    // also in the index; better to drop the pins than to show doubles.
    LOG_ERR("LIB", "recent-book lookup failed; overlay disabled");
    pinnedTotal = 0;
    pinnedRowsAscending.clear();
  }
  Storage.remove(PINNED_ROWS_SORTED_PATH);
}

// The store's books are looked up PINNED_BOOKS_PER_PASS at a time, and the rows
// of those in the index sorted on the card.
bool LibraryListActivity::writePinnedRowsAscending() {
  FixedRecordCardSorter sorter(sizeof(uint16_t), isRowBefore, PINNED_ROWS_RUNS_PATH);
  if (!sorter.isReady()) return false;
  const uint16_t total = index.bookCount();
  RecentBook book;
  for (int firstRank = 0; firstRank < pinnedTotal; firstRank += PINNED_BOOKS_PER_PASS) {
    const size_t bookCount = static_cast<size_t>(std::min(PINNED_BOOKS_PER_PASS, pinnedTotal - firstRank));
    library::BookIdentity identities[PINNED_BOOKS_PER_PASS];
    uint16_t rows[PINNED_BOOKS_PER_PASS];
    for (size_t i = 0; i < bookCount; i++) {
      if (!RECENT_BOOKS.readBookAt(firstRank + static_cast<int>(i), book)) return false;
      identities[i].pathHash = library::clixPathHash(book.path.data(), book.path.size());
      // Size is only a lookup prefilter; 0 (stat failed, e.g. the index handle
      // is the card's one open reader) falls back to hash-only matching.
      identities[i].fileSize = 0;
      HalFile file;
      if (Storage.openFileForRead("LIB", book.path.c_str(), file)) {
        identities[i].fileSize = static_cast<uint32_t>(file.fileSize());
      }
    }
    if (!index.recentRowsFor(identities, bookCount, rows)) return false;
    for (size_t i = 0; i < bookCount; i++) {
      if (rows[i] == 0xFFFF || rows[i] >= total) continue;
      if (!sorter.addRecordAndWriteRunWhenFull(&rows[i])) return false;
    }
  }

  HalFile sortedRows;
  if (!Storage.openFileForWrite("LIB", PINNED_ROWS_SORTED_PATH, sortedRows)) return false;
  const bool written = sorter.writeSortedRecordsAndRemoveRunFile(sortedRows);
  if (!sortedRows.close() || !written || !Storage.openFileForRead("LIB", PINNED_ROWS_SORTED_PATH, sortedRows)) {
    return false;
  }
  uint16_t row = 0;
  uint16_t rowAddedLast = 0xFFFF;
  bool added = true;
  while (added && sortedRows.read(&row, sizeof(row)) == static_cast<int>(sizeof(row))) {
    if (row == rowAddedLast) continue;
    rowAddedLast = row;
    added = pinnedRowsAscending.append(row);
  }
  sortedRows.close();
  return added && pinnedRowsAscending.finishAppending();
}

void LibraryListActivity::openSelectedBook() {
  std::string path;
  if (selectedEntry() < pinnedCount()) {
    RecentBook book;
    if (!readStoreBook(selectedEntry(), book)) return;
    path = book.path;
  } else {
    if (!index.isOpen()) return;
    const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(rowFor(selectedEntry())));
    if (ordinal == 0xFFFF) return;

    library::ClixRecord record{};
    if (!index.readRecord(ordinal, record) || !index.readPath(record, path)) {
      LOG_ERR("LIB", "cannot resolve path for row %d", selectedEntry());
      return;
    }
  }
  openBookByPath(path);
}

// Shared by row activation and the options menu: the reader screen this opens
// has its own surfaces; a lingering tap flash would gray an unrelated element
// there. The index handle is released first — on hardware only one reader can
// hold a file open at a time, and the reader is about to open files of its own.
void LibraryListActivity::openBookByPath(const std::string& path) {
  app.clearTapFlash();
  index.close();
  onSelectBook(path);
}

bool LibraryListActivity::isShelfShown() const {
  return activeTabIndex == BOOKS_TAB && query.empty() && !degraded && index.isOpen();
}

void LibraryListActivity::loadShelfAndResetList() {
  shelf.writeShelfFileWhenIndexChangedAndFindRecentEntries(index);
  auto& nav = activeNav();
  nav.selected = 0;
  nav.top = 0;
}

void LibraryListActivity::openShelfFolderOrBook(const int entry) {
  if (entry < 0 || entry >= shelf.rowCount()) return;
  if (shelf.isFolderOpen()) {
    openBookByPath(shelf.filePath(entry));
    return;
  }
  if (!shelf.isFolder(entry)) {
    openBookByPath(shelf.entry(entry).path);
    return;
  }
  app.clearTapFlash();
  shelfEntriesNav = activeNav();
  shelf.openFolder(index, entry);
  shelfFolderTitle = shelf.openFolderEntry().name;
  // Land on the file last read in this folder.
  const int file = shelf.recentFilePosition();
  auto& nav = activeNav();
  nav.selected = file + 1;
  nav.top = file;
  nav.followOnBuild = true;
  requestUpdate();
}

void LibraryListActivity::closeShelfFolderAndRestoreList() {
  shelf.closeFolder();
  activeNav() = shelfEntriesNav;
  requestUpdate();
}

void LibraryListActivity::activateIndex(const int index) {
  if (isShelfShown()) {
    openShelfFolderOrBook(index);
    return;
  }
  if (groupsCollapsed) {
    expandGroup(index);
  } else {
    openSelectedBook();
  }
}

// Row long-press prompts delete wherever grouping does not own the gesture:
// an active search is already a flat list the reader narrowed down on purpose
// ("find it, hold it, delete it"). Unfiltered Title/Author lists keep
// collapse-to-groups. The Recent shelf always opens the row options menu.
bool LibraryListActivity::deleteEligible() const { return !groupsCollapsed && (!query.empty() || !groupable()); }

void LibraryListActivity::onRowLongPress(const int index) {
  if (isShelfShown()) {
    activateIndex(index);
  } else if (isRecentSort(sortOrder)) {
    showRecentBookOptions(index);
  } else if (deleteEligible()) {
    promptDeleteBook(index);
  } else if (!groupsCollapsed && groupable()) {
    collapseGroups(index);
  } else {
    activateIndex(index);
  }
}

// Recent-shelf long-press menu (button hold and touch long-press). The first
// rows may come from RecentBooksStore; the rest are index rows sorted by
// modification time. Only store rows can be removed from recents.
void LibraryListActivity::showRecentBookOptions(const int entry) {
  if (entry < 0 || entry >= listCount()) return;

  std::string path;
  std::string title;
  const bool isStoreRow = entry < pinnedCount();
  if (isStoreRow) {
    RecentBook book;
    if (!readStoreBook(entry, book)) return;
    path = book.path;
    title = book.title;
  } else {
    if (!index.isOpen()) return;
    const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(rowFor(entry)));
    library::ClixRecord record{};
    std::string author;
    if (ordinal == 0xFFFF || !index.readRecord(ordinal, record) || !index.readPath(record, path) ||
        !rowTextFor(entry, title, author)) {
      LOG_ERR("LIB", "cannot resolve Recent row %d", entry);
      return;
    }
  }

  const char* STORE_OPTIONS[] = {tr(STR_OPEN), tr(STR_REMOVE_FROM_RECENTS), tr(STR_DELETE), tr(STR_LIBRARY_REBUILD)};
  const char* INDEX_OPTIONS[] = {tr(STR_OPEN), tr(STR_DELETE), tr(STR_LIBRARY_REBUILD)};
  app.clearTapFlash();
  optionPopup.show(tr(STR_LIBRARY), title.c_str(), isStoreRow ? STORE_OPTIONS : INDEX_OPTIONS, isStoreRow ? 4 : 3, 0,
                   [this, path, title, isStoreRow](const int choice) {
                     swallowHeldReleases();
                     switch (choice) {
                       case 0:
                         openBookByPath(path);
                         break;
                       case 1:
                         if (isStoreRow) {
                           promptRemoveRecentBook(path, title);
                         } else {
                           promptDeleteBookByPath(path, title);
                         }
                         break;
                       case 2:
                         if (isStoreRow)
                           promptDeleteBookByPath(path, title);
                         else
                           promptRebuildIndex();
                         break;
                       case 3:
                         if (isStoreRow) promptRebuildIndex();
                         break;
                       default:
                         break;
                     }
                   });
  requestUpdate();
}

#if FREEINK_CAP_TOUCH
void LibraryListActivity::swipeDelete(const int entry) {
  activeNav().selected = entry + 1;
  if (isRecentSort(sortOrder) && entry < pinnedCount()) {
    RecentBook book;
    if (readStoreBook(entry, book)) promptDeleteBookByPath(book.path, book.title);
  } else {
    promptDeleteBook(entry);
  }
}
#endif

// Manual index refresh, same card discipline as the onEnter rebuild: the walk
// wants the card to itself, and the render task must not read the index (or
// the filter) around it.
void LibraryListActivity::promptRebuildIndex() {
  RenderLock lock(*this);
  GUI.drawPopup(renderer, tr(STR_LIBRARY_REBUILDING));
  index.close();
  // Reading a new book's title needs one large block; the caches of the list's text sit in its way.
  if (auto* fontCaches = renderer.getFontCacheManager()) fontCaches->releaseSdFontCaches();
  rebuildIndex();
  if (!index.open(library::libraryIndexPath())) LOG_ERR("LIB", "cannot open library index");
  resetAfterRebuild();
  requestUpdate(true);
}

void LibraryListActivity::resetAfterRebuild() {
  // Sort positions, group starts, and pinned rows all point into the old order.
  applyFilter();
  resolvePinned();
  if (isShelfShown()) shelf.writeShelfFileWhenIndexChangedAndFindRecentEntries(index);
  auto& nav = activeNav();
  const int count = listCount();
  if (count == 0) {
    nav.selected = 0;
  } else if (nav.selected > count) {
    nav.selected = count;
  }
  nav.followOnBuild = true;
}

void LibraryListActivity::promptRemoveRecentBook(const std::string& path, const std::string& title) {
  const bool reopenIndex = index.isOpen();
  index.close();
  auto confirmation =
      makeUniqueNoThrow<ConfirmationActivity>(renderer, mappedInput, tr(STR_REMOVE_FROM_RECENTS), title);
  if (!confirmation) {
    LOG_ERR("LIB", "OOM: recent removal confirmation");
    if (reopenIndex && !index.open(library::libraryIndexPath())) LOG_ERR("LIB", "cannot reopen library index");
    return;
  }

  startActivityForResult(std::move(confirmation), [this, path, reopenIndex](const ActivityResult& result) {
    swallowHeldReleases();
    if (reopenIndex && !index.open(library::libraryIndexPath())) LOG_ERR("LIB", "cannot reopen library index");
    if (!result.isCancelled && RECENT_BOOKS.removeByPath(path)) {
      resolvePinned();
      closeRouting();
      auto& nav = activeNav();
      const int count = listCount();
      if (count == 0) {
        nav.selected = 0;
      } else if (nav.selected > count) {
        nav.selected = count;
      }
      nav.followOnBuild = true;
    }
  });
}

void LibraryListActivity::promptDeleteBook(const int entry) {
  if (!index.isOpen() || entry < 0 || entry >= bookRowCount()) return;
  const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(rowFor(entry)));
  if (ordinal == 0xFFFF) return;

  std::string path;
  library::ClixRecord record{};
  if (!index.readRecord(ordinal, record) || !index.readPath(record, path)) {
    LOG_ERR("LIB", "cannot resolve path for row %d", entry);
    return;
  }
  std::string title;
  std::string author;
  rowTextFor(entry, title, author);
  promptDeleteBookByPath(path, title);
}

void LibraryListActivity::promptDeleteBookByPath(const std::string& path, const std::string& title) {
  // The dialog and the delete both want the card; reopen when we resume.
  index.close();
  auto confirmation =
      makeUniqueNoThrow<ConfirmationActivity>(renderer, mappedInput, tr(STR_DELETE_ITEM_CONFIRM), title);
  if (!confirmation) {
    LOG_ERR("LIB", "OOM: delete confirmation");
    if (!index.open(library::libraryIndexPath())) LOG_ERR("LIB", "cannot reopen library index");
    return;
  }

  startActivityForResult(std::move(confirmation), [this, path](const ActivityResult& result) {
    swallowHeldReleases();
    {
      // Same lock rationale as onEnter: the walk wants the card to itself, and
      // the render task must not read the index (or the filter) around the
      // rebuild.
      RenderLock lock(*this);
      if (!result.isCancelled) {
        LOG_DBG("LIB", "deleting %s", path.c_str());
        const bool removed = removeBookFile(path);
        if (!removed) LOG_ERR("LIB", "cannot delete %s", path.c_str());
        RECENT_BOOKS.removeByPath(path);  // saves on removal
        GUI.drawPopup(renderer, tr(STR_LIBRARY_REBUILDING));
        if (!removed || !library::writeLibraryIndexWithoutBookAndInstallIt(path)) {
          // Reading a new book's title needs one large block; the caches of the list's text sit in its way.
          if (auto* fontCaches = renderer.getFontCacheManager()) fontCaches->releaseSdFontCaches();
          rebuildIndex();
        }
      }
      if (!index.open(library::libraryIndexPath())) LOG_ERR("LIB", "cannot reopen library index");
      if (!result.isCancelled) {
        resetAfterRebuild();
      }
    }
    if (!result.isCancelled) {
      closeRouting();
      requestUpdate(true);
    }
  });
}

void LibraryListActivity::openSearch() {
  app.clearTapFlash();
  // No key filtering here on purpose. Greying out the letters that lead nowhere
  // was built, tested on device and removed: a letter you can see but cannot
  // reach reads as a broken keyboard, and the eye keeps returning to it.
  auto keyboard = makeUniqueNoThrow<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_LIBRARY_SEARCH), query, 48,
                                                           InputType::Text);
  if (!keyboard) {
    LOG_ERR("LIB", "OOM: search keyboard");
    return;
  }
  startActivityForResult(std::move(keyboard), [this](const ActivityResult& result) {
    swallowHeldReleases();
    if (result.isCancelled) return;
    query = std::get<KeyboardResult>(result.data).text;
    applyFilter();
    auto& nav = activeNav();
    if (!query.empty() && filteredCount == 0 && !degraded) {
      // Up from the tab bar reopens Search even with no results.
      nav.selected = 0;
    } else {
      // A non-empty result belongs to the list: land on
      // its first surviving row, not on the strip.
      nav.selected = 1;
    }
    nav.top = 0;
    requestUpdate();
  });
}

void LibraryListActivity::stepTab(const int direction) {
  const int next = (activeTab() + (direction > 0 ? 1 : TAB_SLOTS - 1)) % TAB_SLOTS;
  selectTab(next, false);
}

void LibraryListActivity::onTabAction(const int index) {
  app.clearTapFlash();
  selectTab(index, true);
}

void LibraryListActivity::selectTab(const int index, const bool toggleIfActive) {
#if FREEINK_CAP_TOUCH
  closeSwipeDelete();
#endif
  if (index < 0 || index >= TAB_SLOTS) return;
  if (toggleIfActive && index == activeTab()) descendingTabs ^= static_cast<uint8_t>(1u << index);
  sortOrder = orderForTab(index, descendingTabs);
  // The filter and the overlap rows hold positions in the old order, so they
  // must be rebuilt.
  applyFilter();
  activeTabIndex = index;
  if (isShelfShown()) shelf.writeShelfFileWhenIndexChangedAndFindRecentEntries(this->index);
  // Tab changes happen only while the bar owns focus. A tab's remembered row
  // must not pull focus back into the list after the switch.
  auto& nav = activeNav();
  nav.selected = 0;
  nav.top = 0;
  requestUpdate();
}

void LibraryListActivity::toggleSortDirection() { selectTab(activeTab(), true); }

int LibraryListActivity::tabCount() const { return TAB_SLOTS; }

int LibraryListActivity::activeTab() const { return activeTabIndex; }

const char* LibraryListActivity::tabLabel(const int index) const { return tabLabelFor(index); }

fui::TabIndicator LibraryListActivity::tabIndicator(const int index) const {
  if (index != activeTab() || index == BOOKS_TAB) return fui::TabIndicator::None;
  return isDescending(sortOrder) ? fui::TabIndicator::Down : fui::TabIndicator::Up;
}

int LibraryListActivity::bookRowCount() const {
  if (!query.empty()) return static_cast<int>(filteredCount);
  if (openedOnly()) return pinnedTotal;
  // Pinned books already in the index are skipped below the pins, not doubled;
  // pinned books the index missed still show, so the difference stays split.
  const int pinned = pinnedCount();
  return static_cast<int>(index.bookCount()) + (pinned > 0 ? pinned - static_cast<int>(pinnedRowsAscending.count()) : 0);
}

int LibraryListActivity::listCount() const {
  if (isShelfShown()) return shelf.rowCount();
  return groupsCollapsed ? static_cast<int>(groupCount) : bookRowCount();
}

// Entry position on screen to row position in the sort order. Identity while
// unfiltered and unpinned, so the shelf costs nothing when nothing is typed.
// With pins active, entries below pinnedCount() belong to the store and must
// not reach this; the rest walk past the pinned books' own sort rows.
int LibraryListActivity::rowFor(const int entry) const {
  if (!query.empty()) {
    if (entry < 0 || entry >= static_cast<int>(filteredCount)) return 0;
    return filtered.valueAt(static_cast<uint32_t>(entry));
  }
  const int pinned = pinnedCount();
  if (pinned == 0) return entry;
  // The entry counts the rows that are not pinned, from the end of the RecentAsc
  // order when the newest come first.
  const uint32_t place = static_cast<uint32_t>(entry - pinned);
  if (!isDescending(sortOrder)) return static_cast<int>(pinnedRowsAscending.missingNumberAt(place));
  const uint32_t total = index.bookCount();
  const uint32_t unpinnedRows = total - pinnedRowsAscending.count();
  return static_cast<int>(total - 1 - pinnedRowsAscending.missingNumberAt(unpinnedRows - 1 - place));
}

bool LibraryListActivity::groupable() const { return !degraded && !isRecentSort(sortOrder) && bookRowCount() > 0; }

uint32_t LibraryListActivity::titleInitialFor(const int entry) {
  const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(rowFor(entry)));
  library::ClixRecord record{};
  if (ordinal == 0xFFFF || !index.readRecord(ordinal, record)) return 0;
  return library::foldedGroupInitial(std::string_view(record.fold, record.foldLen));
}

bool LibraryListActivity::buildGroupStarts() {
  const int count = bookRowCount();
  if (count <= 0) return false;

  groupStarts.clear();
  groupCount = 0;
  uint32_t previousInitial = 0;
  std::string previousAuthor;
  std::string title;
  std::string author;
  previousAuthor.reserve(128);
  title.reserve(128);
  author.reserve(128);
  for (int entry = 0; entry < count; entry++) {
    bool startsGroup = entry == 0;
    if (isAuthorSort(sortOrder)) {
      rowTextFor(entry, title, author);
      startsGroup = startsGroup || author != previousAuthor;
      previousAuthor = author;
    } else {
      const uint32_t initial = titleInitialFor(entry);
      startsGroup = startsGroup || initial != previousInitial;
      previousInitial = initial;
    }
    if (startsGroup && !groupStarts.append(static_cast<uint16_t>(entry))) break;
  }
  if (!groupStarts.finishAppending()) {
    LOG_ERR("LIB", "cannot write the group map");
    groupStarts.clear();
    return false;
  }
  groupCount = static_cast<uint16_t>(groupStarts.count());
  LOG_DBG("LIB", "group map: %u groups", static_cast<unsigned>(groupCount));
  return groupCount > 0;
}

int LibraryListActivity::groupForBook(const int bookEntry) const {
  // Group starts ascend: the last group that starts at or before the book, by halving.
  int low = 0;
  int high = groupCount;
  while (high - low > 1) {
    const int middle = low + (high - low) / 2;
    if (groupStarts.valueAt(static_cast<uint32_t>(middle)) <= bookEntry) {
      low = middle;
    } else {
      high = middle;
    }
  }
  return low;
}

bool LibraryListActivity::collapseGroups(const int bookEntry) {
  if (!groupable() || !buildGroupStarts()) return false;
  expandedNav = activeNav();
  groupsCollapsed = true;
  auto& nav = activeNav();
  nav.reset(groupForBook(bookEntry) + 1);
  requestUpdate();
  return true;
}

void LibraryListActivity::expandGroup(const int groupEntry) {
  if (!groupsCollapsed || groupEntry < 0 || groupEntry >= groupCount) return;
  const int bookEntry = groupStarts.valueAt(static_cast<uint32_t>(groupEntry));
  groupsCollapsed = false;
  activeNav() = expandedNav;
  auto& nav = activeNav();
  nav.selected = bookEntry + 1;
  nav.top = bookEntry;
  nav.followOnBuild = true;
  requestUpdate();
}

void LibraryListActivity::restoreExpandedList() {
  if (!groupsCollapsed) return;
  groupsCollapsed = false;
  activeNav() = expandedNav;
  requestUpdate();
}

// One pass over the sort order, keeping what matches. No index, no cache: at the
// 4096-book format cap this is 4096 comparisons of at most 96 bytes. A result
// list that cannot be written fails back to an explicit message.
void LibraryListActivity::applyFilter() {
  forgetKeptRows();
  groupsCollapsed = false;
  groupCount = 0;
  filtered.clear();
  filteredCount = 0;
  filterFailed = false;
  // The header shows the active query in place of the screen title, so the
  // reader can see what narrowed the list without reopening the keyboard.
  headerSearchTitle = query.empty() ? std::string() : "“" + query + "”";
  if (query.empty()) return;

  const std::string needle = library::fold(query);
  const int total = static_cast<int>(index.bookCount());
  if (total <= 0) return;

  bool listed = true;
  std::string author;
  for (int row = 0; listed && row < total; row++) {
    const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(row));
    library::ClixRecord record{};
    if (ordinal == 0xFFFF || !index.readRecord(ordinal, record)) continue;
    if (library::matchesQuery(std::string_view(record.fold, record.foldLen), needle)) {
      listed = filtered.append(static_cast<uint16_t>(row));
      continue;
    }
    // The stored fold covers the title only, so the author has to be read and
    // folded here. That is the search most worth having: the reader who knows
    // the author usually also knows where the book is, while "emily" finding
    // Alice Hunter is the case the shelf exists to answer.
    author.clear();
    if (index.readAuthor(record, author) && library::matchesQuery(library::fold(author), needle)) {
      listed = filtered.append(static_cast<uint16_t>(row));
    }
  }
  if (!listed || !filtered.finishAppending()) {
    LOG_ERR("LIB", "cannot write the search result list");
    filtered.clear();
    filterFailed = true;
    return;
  }
  filteredCount = static_cast<uint16_t>(filtered.count());
}

// Staged back-out, shared by the Back button and the header's back arrow:
// clear the search, expand collapsed groups, return focus to the tabs, then
// leave for home.
void LibraryListActivity::handleBackAction() {
  auto& nav = activeNav();
  if (!query.empty()) {
    query.clear();
    applyFilter();
    nav.selected = 0;
    nav.top = 0;
    requestUpdate();
  } else if (groupsCollapsed) {
    restoreExpandedList();
  } else if (isShelfShown() && shelf.isFolderOpen()) {
    closeShelfFolderAndRestoreList();
  } else if (!tabsFocused() && !degraded) {
    // Keep the current list and viewport while returning focus to the tabs.
    nav.selected = 0;
    requestUpdate();
  } else {
    onGoHome();
  }
}

void LibraryListActivity::searchActionTrampoline(const fui::ActionEvent&, void* user) {
  static_cast<LibraryListActivity*>(user)->openSearch();
}

void LibraryListActivity::backActionTrampoline(const fui::ActionEvent&, void* user) {
  static_cast<LibraryListActivity*>(user)->handleBackAction();
}

void LibraryListActivity::rebuildActionTrampoline(const fui::ActionEvent&, void* user) {
  static_cast<LibraryListActivity*>(user)->promptRebuildIndex();
}

// Title and author for one entry, read straight from the index. Only ever
// called for rows about to be drawn, so at most a screenful of strings exists
// at once.
bool LibraryListActivity::rowTextFor(const int entry, std::string& title, std::string& author, std::string* fileName) {
  title.clear();
  author.clear();
  if (fileName) fileName->clear();
  if (entry < pinnedCount()) {
    RecentBook book;
    if (!readStoreBook(entry, book)) return false;
    title = book.title;
    author = book.author;
    if (fileName) *fileName = book.path;
    return true;
  }
  const uint16_t ordinal = index.ordinalForRow(sortOrder, static_cast<uint16_t>(rowFor(entry)));
  library::ClixRecord record{};
  if (ordinal != 0xFFFF && index.readRecord(ordinal, record)) {
    // The build already decided both fields — from the book's own metadata when
    // it has any, and with one spelling chosen per author across the library.
    // Re-parsing the name here would throw that away, and only works while the
    // name still looks like "Title - Author".
    if (!index.readAuthor(record, author)) author.clear();
    // The stored title when the book gave one, the filename otherwise.
    if (!index.readTitle(record, title) || title.empty()) index.readName(record, title);
    if (fileName) index.readName(record, *fileName);
  }
  if (title.empty()) title = tr(STR_LIBRARY_UNKNOWN_TITLE);
  return true;
}

bool LibraryListActivity::handleCustomInput() {
  if (optionPopup.handleInput(mappedInput, [this] { requestUpdate(); })) return true;

  if (lockNextConfirmRelease && mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    lockNextConfirmRelease = false;
    return true;
  }
  if (lockNextBackRelease && mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    lockNextBackRelease = false;
    return true;
  }

  keepNeighbouringRowsAndLoadTheirGlyphsWhileIdle();
  return false;
}

uint32_t LibraryListActivity::viewOfKeptRows() const {
  const bool shelfShown = isShelfShown();
  return static_cast<uint32_t>(listCount()) << 12 | static_cast<uint32_t>(sortOrder) << 4 |
         static_cast<uint32_t>(activeTabIndex) << 2 | (shelfShown ? 2u : 0u) | (query.empty() ? 0u : 1u);
}

// viewOfKeptRows() and whether the rows are those of an open folder or of collapsed groups.
uint32_t LibraryListActivity::viewShown() const {
  uint32_t view = viewOfKeptRows();
  if (groupsCollapsed) view ^= 0x40000000u;
  if (isShelfShown() && shelf.isFolderOpen()) {
    view ^= 0x80000000u ^ (static_cast<uint32_t>(shelf.openEntryPosition()) << 20);
  }
  return view;
}

bool LibraryListActivity::selectionMoveChangesOnlyRows() const { return viewBuiltKnown && viewShown() == viewBuilt; }

void LibraryListActivity::forgetKeptRows() {
  for (KeptRow& row : keptRows) row.entry = -1;
  viewBuiltKnown = false;
  keptRowsShown = false;
  keptRowGlyphsLoaded = false;
  shownRowGlyphsLoaded = false;
  neighbouringRowsKept = false;
}

void LibraryListActivity::dropKeptRowsOfOtherViewAndSetShownPage(const size_t rowsPerPage, const int top) {
  const size_t rowsKept = rowsPerPage * (KEPT_PAGES + 1);
  const uint32_t view = viewOfKeptRows();
  if (keptRows.size() != rowsKept || view != keptRowsView) {
    keptRows.assign(rowsKept, KeptRow{});
    keptRowsView = view;
    keptRowGlyphsLoaded = false;
    shownRowGlyphsLoaded = false;
  }
  if (top != keptRowsTop) {
    neighbouringRowsKept = false;
    shownRowGlyphsLoaded = false;
  }
  keptRowsTop = top;
  keptRowsPerPage = static_cast<int>(rowsPerPage);
  keptRowsShown = true;
}

bool LibraryListActivity::readRow(const int entry, KeptRow& row) {
  row.title.clear();
  row.detail.clear();
  row.file.clear();
  row.initial = 0;
  row.folder = false;
  if (!isShelfShown()) {
    if (!rowTextFor(entry, row.title, row.detail, &row.file)) return false;
    if (!isRecentSort(sortOrder) && !isAuthorSort(sortOrder)) row.initial = titleInitialFor(entry);
    return true;
  }
  const LibraryBookShelf::Entry shelfEntry = shelf.entry(entry);
  if (shelfEntry.path.empty()) return false;
  row.title = shelfEntry.name;
  row.folder = shelfEntry.fileCount > 1;
  if (!row.folder) {
    row.file = shelfEntry.path;
    return true;
  }
  char text[160];
  if (shelfEntry.recentFile.empty()) {
    snprintf(text, sizeof(text), tr(STR_LIBRARY_BOOK_FILES_FORMAT), static_cast<int>(shelfEntry.fileCount));
  } else {
    snprintf(text, sizeof(text), tr(STR_LIBRARY_BOOK_LAST_READ_FORMAT), shelfEntry.recentFile.c_str());
  }
  row.detail = text;
  return true;
}

const LibraryListActivity::KeptRow* LibraryListActivity::keepRowAt(const int entry) {
  KeptRow& row = keptRows[static_cast<size_t>(entry) % keptRowsNearShown()];
  if (row.entry == entry) return &row;
  // Kept as a row of the other end of the list, which the list has now come to: it changes places.
  for (size_t slot = keptRowsNearShown(); slot < keptRows.size(); ++slot) {
    if (keptRows[slot].entry != entry) continue;
    std::swap(row, keptRows[slot]);
    keptRows[slot].entry = -1;
    return &row;
  }
  row.entry = -1;
  if (!readRow(entry, row)) return nullptr;
  row.entry = entry;
  keptRowGlyphsLoaded = false;
  return &row;
}

// One reading of each font for every kept row at once: the rows of the page shown first, so that
// they are the ones loaded when not all fit, then the page after it, then the page before it.
// With `shownPageOnly`, the rows of the page shown alone: what drawing them has to wait for.
void LibraryListActivity::loadGlyphsOfKeptRows(const bool shownPageOnly) {
  if (shownPageOnly ? shownRowGlyphsLoaded : keptRowGlyphsLoaded) return;
  struct TextOfKeptRows {
    const LibraryListActivity* list;
    bool details;
  };
  const auto textOfKeptRow = [](const void* context, const uint32_t place) -> const char* {
    const auto& texts = *static_cast<const TextOfKeptRows*>(context);
    const LibraryListActivity& list = *texts.list;
    const int perPage = list.keptRowsPerPage;
    const int placeInt = static_cast<int>(place);
    if (place >= list.keptRowsNearShown()) {
      // The rows of the other end of the list come last.
      const KeptRow& row = list.keptRows[place];
      if (row.entry < 0) return nullptr;
      return texts.details ? row.detail.c_str() : row.title.c_str();
    }
    const int entry = placeInt < 2 * perPage ? list.keptRowsTop + placeInt : list.keptRowsTop - (placeInt - 2 * perPage) - 1;
    if (entry < 0) return nullptr;
    const KeptRow& row = list.keptRows[static_cast<size_t>(entry) % list.keptRowsNearShown()];
    if (row.entry != entry) return nullptr;
    return texts.details ? row.detail.c_str() : row.title.c_str();
  };
  const TextOfKeptRows titles{this, false};
  const TextOfKeptRows details{this, true};
  const auto rowCount = static_cast<uint32_t>(shownPageOnly ? static_cast<size_t>(keptRowsPerPage) : keptRows.size());
  const bool boldTitles = UITheme::getInstance().getMetrics().listTitleBold;
  renderer.prewarmFallbackText(uiScaleSpec().bodyFontId, textOfKeptRow, &titles, rowCount,
                               boldTitles ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
  renderer.prewarmFallbackText(uiScaleSpec().smallFontId, textOfKeptRow, &details, rowCount);
  shownRowGlyphsLoaded = true;
  if (!shownPageOnly) keptRowGlyphsLoaded = true;
}

// A row a time it is asked, so that a button pressed meanwhile waits for one row at most. Once the
// rows of both pages are kept, their characters' shapes are loaded in one go.
void LibraryListActivity::keepNeighbouringRowsAndLoadTheirGlyphsWhileIdle() {
  if (!keptRowsShown || (neighbouringRowsKept && keptRowGlyphsLoaded)) return;
  if (mappedInput.isPressed(MappedInputManager::Button::NavNext) ||
      mappedInput.isPressed(MappedInputManager::Button::NavPrevious) ||
      mappedInput.isPressed(MappedInputManager::Button::Confirm) ||
      mappedInput.isPressed(MappedInputManager::Button::Back)) {
    return;
  }
  RenderLock lock(RenderLock::Mode::Try);
  if (!lock.ownsLock() || !keptRowsShown || viewOfKeptRows() != keptRowsView || !index.isOpen()) return;

  const int count = listCount();
  const int firstAfter = keptRowsTop + keptRowsPerPage;
  for (int place = 0; place < 2 * keptRowsPerPage && !neighbouringRowsKept; ++place) {
    const int entry = place < keptRowsPerPage ? firstAfter + place : keptRowsTop - (place - keptRowsPerPage) - 1;
    if (entry < 0 || entry >= count) continue;
    if (keptRows[static_cast<size_t>(entry) % keptRowsNearShown()].entry == entry) continue;
    // A row that cannot be read ends the keeping for this page, or it would be tried without end.
    if (keepRowAt(entry)) return;
    break;
  }
  // The page at the other end of the list, when the page shown is at one end: stepping past
  // that end lands there. A list short enough has all its rows among the ones near the shown.
  const int rowsNearShown = static_cast<int>(keptRowsNearShown());
  const bool atStart = keptRowsTop < keptRowsPerPage;
  const bool atEnd = keptRowsTop + 2 * keptRowsPerPage >= count;
  for (int place = 0; place < keptRowsPerPage && !neighbouringRowsKept && (atStart || atEnd); ++place) {
    const int entry = atStart ? count - 1 - place : place;
    if (entry < 0 || entry >= count) break;
    if (count <= rowsNearShown) {
      if (keptRows[static_cast<size_t>(entry)].entry == entry) continue;
      if (keepRowAt(entry)) return;
      break;
    }
    KeptRow& row = keptRows[static_cast<size_t>(rowsNearShown + place)];
    if (row.entry == entry || keptRows[static_cast<size_t>(entry % rowsNearShown)].entry == entry) continue;
    row.entry = -1;
    if (!readRow(entry, row)) break;
    row.entry = entry;
    keptRowGlyphsLoaded = false;
    return;
  }
  neighbouringRowsKept = true;
  loadGlyphsOfKeptRows(false);
}

bool LibraryListActivity::handleButtons() {
  const int count = listCount();

  // Every hold action fires at the threshold, mid-hold, including the ones
  // that open a dialog (remove-recent, delete). The release that follows is
  // armed as suppressed by wasLongPressed() and consumed globally by
  // ActivityManager::loop() before any activity runs, so it cannot land in
  // the freshly opened confirmation and select its default.
  if (mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, LONG_PRESS_MS)) {
    if (isShelfShown()) {
      // The shelf has no sort to flip and no row menu: a hold is a press.
      if (!tabsFocused() && count > 0) activateIndex(selectedEntry());
    } else if (tabsFocused()) {
      if (!degraded) toggleSortDirection();
    } else if (isRecentSort(sortOrder)) {
      showRecentBookOptions(selectedEntry());
    } else if (deleteEligible()) {
      if (count > 0) promptDeleteBook(selectedEntry());
    } else if (!groupsCollapsed && groupable()) {
      collapseGroups(selectedEntry());
    } else {
      activateIndex(selectedEntry());
    }
    return true;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    handleBackAction();
    return true;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    if (tabsFocused()) {
      stepTab(1);
      return true;
    }
    if (count > 0) activateIndex(selectedEntry());
    return true;
  }

  return false;
}

void LibraryListActivity::navigateButtons() {
  const int count = listCount();
  if (mappedInput.wasPressed(MappedInputManager::Button::NavNext) ||
      mappedInput.wasPressed(MappedInputManager::Button::NavPrevious)) {
    navigationStartedOnTabs = tabsFocused();
  }
  buttonNavigator.onNextPress([this, count] {
    if (count > 0) moveRingTo(ringPos() == count ? 1 : ringPos() + 1);
  });
  buttonNavigator.onPreviousPress([this, count] {
    if ((!navigationStartedOnTabs || degraded) && count > 0) {
      moveRingTo(ringPos() <= 1 ? count : ringPos() - 1);
    }
  });
  // Search is an activation: defer it so holding Previous can still step tabs.
  buttonNavigator.onPreviousRelease([this] {
    if (navigationStartedOnTabs && tabsFocused() && !degraded) openSearch();
  });
  // A held button steps tabs while the strip has focus (the base behaviour
  // Settings keeps) and page-jumps once the selection is down in the rows,
  // where fast travel through a long shelf is what a hold means.
  buttonNavigator.onNextContinuous([this, count] {
    if (navigationStartedOnTabs) {
      activeNav().selected = 0;
      stepTab(1);
    } else if (count > 0) {
      moveRingTo(ButtonNavigator::nextPageIndex(selectedEntry(), count, activeNav().pageRows()) + 1);
    }
  });
  buttonNavigator.onPreviousContinuous([this, count] {
    if (navigationStartedOnTabs) {
      activeNav().selected = 0;
      stepTab(-1);
    } else if (count > 0) {
      moveRingTo(ButtonNavigator::previousPageIndex(selectedEntry(), count, activeNav().pageRows()) + 1);
    }
  });
}

void LibraryListActivity::buildShelfRows(UiScreen& screen) {
  auto& nav = activeNav();
  const int count = shelf.rowCount();
  const bool folderOpen = shelf.isFolderOpen();

  fui::ListProps props;
  props.count = static_cast<uint16_t>(count);
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch | fui::InputLongPress;
  props.labelText = screen.theme().bodyText;
  props.labelText.maxLines = 1;
  props.rowGap = std::max<int16_t>(screen.theme().listRowGap, 6);
  props.headerUnderline = false;
  props.valueInset = 8;
  syncTabListViewport(screen, props);

  // Same reusable window as the flat list: titles hold the row label, authors the second line or
  // the value at the right.
  const size_t cap = static_cast<size_t>(nav.visibleRows > 0 ? nav.visibleRows : 1) + 1;
  if (winTitles.size() < cap) winTitles.resize(cap);
  if (winAuthors.size() < cap) winAuthors.resize(cap);
  winItems.clear();
  if (winItems.capacity() < cap) winItems.reserve(cap);

  const int windowStart = static_cast<int>(props.topIndex);
  const std::string recentFile = folderOpen ? shelf.openFolderEntry().recentFile : std::string();
  if (folderOpen) {
    keptRowsShown = false;
  } else {
    dropKeptRowsOfOtherViewAndSetShownPage(cap, windowStart);
  }
  int rows = 0;
  for (int entry = windowStart; entry < count && rows < static_cast<int>(cap); entry++, rows++) {
    std::string& label = winTitles[static_cast<size_t>(rows)];
    std::string& detail = winAuthors[static_cast<size_t>(rows)];
    detail.clear();
    fui::ListItem item;
    if (folderOpen) {
      const std::string& fileName = shelf.file(entry).name;
      label = LibraryBookShelf::withoutExtension(fileName);
      item.icon = listIconFor(UITheme::getFileIcon(fileName), 32);
      if (!recentFile.empty() && label == recentFile) item.value = tr(STR_LIBRARY_BOOK_READING);
    } else {
      const KeptRow* row = keepRowAt(entry);
      if (!row) continue;
      label = row->title;
      if (row->folder) {
        detail = row->detail;
        item.subtitle = detail.c_str();
      } else {
        item.icon = listIconFor(UITheme::getFileIcon(row->file), 32);
      }
    }
    item.label = label.c_str();
    item.actionValue = static_cast<int16_t>(entry);
    winItems.push_back(item);
  }

  props.items = winItems.data();
  props.itemsWindowFirst = static_cast<uint16_t>(windowStart);
  props.itemsWindowCount = static_cast<uint16_t>(winItems.size());
  if (keptRowsShown) loadGlyphsOfKeptRows(true);
  screen.list(props);
}

void LibraryListActivity::buildRows(UiScreen& screen) {
  viewBuilt = viewShown();
  viewBuiltKnown = true;
  if (isShelfShown()) {
    buildShelfRows(screen);
    return;
  }
  auto& nav = activeNav();
  const int count = listCount();
  const bool authorGrouped = isAuthorSort(sortOrder);
  const bool grouped = !isRecentSort(sortOrder);

  fui::ListProps props;
  props.count = static_cast<uint16_t>(count);
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch | fui::InputLongPress;
  props.labelText = screen.theme().bodyText;
  props.labelText.maxLines = 1;
  // Breathing room between rows; the dense theme default packs the two-line
  // rows edge-to-edge.
  props.rowGap = std::max<int16_t>(screen.theme().listRowGap, 6);
  props.headerUnderline = false;
  syncTabListViewport(screen, props);

  // Keep one extra entry in the reusable window for a clipped trailing row.
  const size_t cap = static_cast<size_t>(nav.visibleRows > 0 ? nav.visibleRows : 1) + 1;
  if (winTitles.size() < cap) winTitles.resize(cap);
  if (winAuthors.size() < cap) winAuthors.resize(cap);
  if (!groupsCollapsed && winHeaders.size() < cap) winHeaders.resize(cap);
  winItems.clear();
  if (winItems.capacity() < cap) winItems.reserve(cap);

  int rows = 0;
  int headers = 0;
  uint32_t previousInitial = 0;
  std::string rowFile;
  rowFile.reserve(128);
  // Capture this after syncTabListViewport(), which may clamp nav.top.
  const int windowStart = static_cast<int>(props.topIndex);
  if (groupsCollapsed) {
    keptRowsShown = false;
  } else {
    dropKeptRowsOfOtherViewAndSetShownPage(cap, windowStart);
  }
  for (int entry = windowStart; entry < count && rows < static_cast<int>(cap); entry++) {
    std::string& title = winTitles[static_cast<size_t>(rows)];
    std::string& author = winAuthors[static_cast<size_t>(rows)];
    fui::ListItem item;
    if (groupsCollapsed) {
      const int bookEntry = groupStarts.valueAt(static_cast<uint32_t>(entry));
      if (authorGrouped) {
        rowTextFor(bookEntry, title, author);
        formatAuthorHeading(author, title);
      } else {
        formatInitialHeading(titleInitialFor(bookEntry), title);
      }
    } else {
      const KeptRow* row = keepRowAt(entry);
      if (!row) continue;
      title = row->title;
      author = row->detail;
      rowFile = row->file;
      uint32_t initial = 0;
      bool startsGroup = false;
      if (authorGrouped) {
        startsGroup = rows == 0 || author != winAuthors[static_cast<size_t>(rows - 1)];
      } else if (grouped) {
        initial = row->initial;
        startsGroup = rows == 0 || initial != previousInitial;
        previousInitial = initial;
      }
      if (startsGroup) {
        std::string& heading = winHeaders[static_cast<size_t>(headers++)];
        if (authorGrouped)
          formatAuthorHeading(author, heading);
        else
          formatInitialHeading(initial, heading);
        item.sectionHeading = heading.c_str();
      }
      if (!authorGrouped && !author.empty()) item.subtitle = author.c_str();
    }

    item.label = title.c_str();
    // Group headings stay bare; every book row gets its file-type icon.
    if (!groupsCollapsed && !rowFile.empty()) item.icon = listIconFor(UITheme::getFileIcon(rowFile), 32);
    item.actionValue = static_cast<int16_t>(entry);
    winItems.push_back(item);
    rows++;
  }

  props.items = winItems.data();
  props.itemsWindowFirst = static_cast<uint16_t>(windowStart);
  props.itemsWindowCount = static_cast<uint16_t>(winItems.size());
#if FREEINK_CAP_TOUCH
  configureSwipeDelete(screen, props);
#endif
  if (keptRowsShown) loadGlyphsOfKeptRows(true);
  screen.list(props);
#if defined(ENABLE_SERIAL_LOG) && LOG_LEVEL >= 2
  const int next = nav.drawnRows;
  const auto body = screen.body();
  LOG_DBG("LIB", "page tab=%d top=%d full=%d loaded=%d body=%d..%d next=%d title=%s", activeTabIndex, windowStart,
          nav.drawnRows, rows, body.y, body.bottom(),
          next < rows ? winItems[static_cast<size_t>(next)].actionValue : -1,
          next < rows ? winItems[static_cast<size_t>(next)].label : "<none>");
  LOG_DBG("LIB", "page first=%d title=%s", rows > 0 ? winItems[0].actionValue : -1,
          rows > 0 ? winItems[0].label : "<none>");
#endif
}

void LibraryListActivity::formatInitialHeading(uint32_t initial, std::string& out) {
  out.clear();
  if (initial == 0) {
    out.push_back('#');
    return;
  }
  if (initial >= 'a' && initial <= 'z') initial -= 'a' - 'A';
  utf8AppendCodepoint(initial, out);
}

void LibraryListActivity::formatAuthorHeading(const std::string& author, std::string& out) const {
  out = author.empty() ? std::string(tr(STR_LIBRARY_UNKNOWN_AUTHOR)) : author;
  if (author.empty()) return;
  const size_t lastSpace = out.find_last_of(' ');
  if (lastSpace != std::string::npos && lastSpace + 1 < out.size()) {
    out = out.substr(lastSpace + 1) + ", " + out.substr(0, lastSpace);
  }
}

void LibraryListActivity::buildHeader(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto& theme = screen.theme();
  fui::HeaderProps header;
  header.title = headerTitle();
  header.titleText = theme.titleText;
  header.titleText.align = theme.headerTitleAlign;
  header.sidePadding = theme.headerSidePadding;
  header.minTouchSize = theme.minTouchSize;
  header.styles = theme.popup;
  if (header.styles.normal.border.kind == fui::PaintKind::None && theme.headerUnderline > 0) {
    header.styles.normal.border = fui::Paint::solid(fui::Color::Black);
    header.styles.normal.borderWidth = theme.headerUnderline;
  }
  header.trailingStyles = fui::plainStyles(fui::Paint::solid(fui::Color::Black));
  header.borderEdges = fui::EdgeBottom;
  // Same battery/clock band as every GUI.drawHeader screen; the header
  // heights are unified across themes, so the buttons derive from the band.
  GUI.applyHeaderStatus(renderer, header);
  if (mappedInput.hasTouch()) {
    header.leadingIcon = fui::bitmapFromIcon(icon_header_back_32);
    header.leadingAction = ACTION_BACK;
  }
  if (!degraded) {
    // Keep both touch actions together on the right; button boards reach
    // rebuild through the row options menu.
    header.trailingIcon = fui::bitmapFromIcon(icon_search_32);
    header.trailingAction = ACTION_SEARCH;
    if (mappedInput.hasTouch()) {
      header.trailingAdjacentIcon = fui::bitmapFromIcon(icon_refresh_cw_32);
      header.trailingAdjacentAction = ACTION_REBUILD;
    }
    // Vertical placement comes from applyHeaderStatus: buttons center on the
    // unified band.
  }
  const auto frameRect = screen.frame().screen();
  // Header and tabs share a screen-relative boundary, independent of bezel insets.
  const fui::Rect band = BaseTheme::headerBand(renderer,
                                               fui::Rect{frameRect.x, static_cast<int16_t>(metrics.topPadding),
                                                         frameRect.width, static_cast<int16_t>(metrics.headerHeight)},
                                               header);
  fui::header(screen.frame(), band, header);
}

void LibraryListActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  // The position readout owns the line above the hints; rows must not overlap
  // it.
  constexpr int READOUT_GAP = 4;  // the list's fold sits just above the readout's line box
  const int16_t readoutReserved = static_cast<int16_t>(renderer.getLineHeight(SMALL_FONT_ID) + READOUT_GAP);
  const Rect area = UITheme::getContentArea(renderer);
  const auto bottomInset = static_cast<int16_t>(renderer.getScreenHeight() - area.y - area.height);
  buildHeader(screen);
  screen.setContentMarginFromScreen(
      fui::Insets{static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), 0,
                  static_cast<int16_t>(bottomInset + metrics.buttonHintsHeight + readoutReserved), 0});

  if (!degraded) buildTabBar(screen);
  if ((isShelfShown() ? shelf.rowCount() : bookRowCount()) == 0) {
    const char* message = tr(STR_LIBRARY_NO_RESULTS);
    if (filterFailed) {
      message = tr(STR_LIBRARY_SEARCH_UNAVAILABLE);
    } else if (openedOnly() && index.bookCount() > 0) {
      message = tr(STR_LIBRARY_NO_OPENED);
    } else if (query.empty()) {
      message = tr(STR_LIBRARY_EMPTY);
    }
    screen.centeredText(message);
    return;
  }
  buildRows(screen);
}

// "12/69 books" at the bottom right: which book is selected, out of how many.
//
// NOT a page count. How many rows fit varies with the view (author headings
// consume band height), so a page total grows and shrinks as you scroll. The
// book position is stable by construction, and it answers the question the
// reader actually has: how far in am I, and how much is left.
void LibraryListActivity::drawPositionReadout() const {
  const int count = listCount();
  if (count <= 0) return;

  char buf[32];
  const char* positionFormat = groupsCollapsed ? tr(STR_LIBRARY_GROUP_POSITION) : tr(STR_LIBRARY_POSITION);
  snprintf(buf, sizeof(buf), positionFormat, selectedEntry() + 1, count);
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int width = renderer.getTextWidth(SMALL_FONT_ID, buf);
  // Bottom-right of the viewable area, clear of the bezel and rounded corner.
  const Rect area = UITheme::getContentArea(renderer);
  const int right = std::max(renderer.getScreenWidth() - area.x - area.width, bottomCornerClearance());
  const int x = renderer.getScreenWidth() - right - width - SIDE_PADDING;
  const int y = area.y + area.height - metrics.buttonHintsHeight - renderer.getLineHeight(SMALL_FONT_ID);
  renderer.drawText(SMALL_FONT_ID, x, y, buf, true);
}

const char* LibraryListActivity::headerTitle() const {
  if (!headerSearchTitle.empty()) return headerSearchTitle.c_str();
  if (isShelfShown() && shelf.isFolderOpen()) return shelfFolderTitle.c_str();
  return degraded ? tr(STR_LIBRARY_TITLE_UNSORTED) : tr(STR_LIBRARY);
}

void LibraryListActivity::drawHoldHelp() const {
  // The shelf has no hold actions to explain.
  if (mappedInput.hasTouch() || groupsCollapsed || isShelfShown()) return;
  const char* help = nullptr;
  if (tabsFocused() && !degraded)
    help = tr(STR_LIBRARY_HOLD_SORT);
  else if (!tabsFocused() && isRecentSort(sortOrder) && listCount() > 0)
    help = tr(STR_LIBRARY_HOLD_OPTIONS);  // recent rows: hold opens the row menu
  else if (!tabsFocused() && deleteEligible() && listCount() > 0)
    help = tr(STR_HOLD_OPEN_TO_DELETE);
  else if (!tabsFocused() && groupable())
    help = tr(STR_LIBRARY_HOLD_GROUPS);
  if (!help) return;

  const auto& metrics = UITheme::getInstance().getMetrics();
  const int lineHeight = renderer.getLineHeight(SMALL_FONT_ID);
  const Rect area = UITheme::getContentArea(renderer);
  const int left = std::max(area.x, bottomCornerClearance());
  const int y = area.y + area.height - metrics.buttonHintsHeight - lineHeight;
  GUI.drawHelpText(renderer,
                   Rect{left + SIDE_PADDING, y, renderer.getScreenWidth() / 2 - left - SIDE_PADDING, lineHeight}, help);
}

// OptionPopup is a self-contained modal: it owns the whole frame (hints
// included) whenever it is up, mirroring the FileBrowser pattern.
void LibraryListActivity::render(RenderLock&& lock) {
  if (optionPopup.processRender(renderer, mappedInput)) return;
  UiTabListActivity::render(std::move(lock));
}

// The line above the button hints: which book is selected, and beside it the help for holding.
void LibraryListActivity::drawFooterPartsThatFollowSelection() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int lineHeight = renderer.getLineHeight(SMALL_FONT_ID);
  const Rect area = UITheme::getContentArea(renderer);
  const int y = area.y + area.height - metrics.buttonHintsHeight - lineHeight;
  renderer.fillRect(0, y, renderer.getScreenWidth(), lineHeight, false);
  drawPositionReadout();
  drawHoldHelp();
}

void LibraryListActivity::drawFooter() {
  drawPositionReadout();
  drawHoldHelp();

  const bool shelfFolderOpen = isShelfShown() && shelf.isFolderOpen();
  const bool backGoesHome = tabsFocused() && !groupsCollapsed && query.empty() && !shelfFolderOpen;
  const char* backLabel = backGoesHome ? tr(STR_HOME) : tr(STR_BACK);
  const char* confirmLabel = groupsCollapsed ? tr(STR_SELECT) : tr(STR_OPEN);
  const bool canSearch = tabsFocused() && !degraded;
  const auto labels = mappedInput.mapLabels(backLabel, tabsFocused() ? tr(STR_TOGGLE) : confirmLabel,
                                            canSearch ? tr(STR_SEARCH) : tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}
