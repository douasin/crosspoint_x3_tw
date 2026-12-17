#pragma once

#include <cstddef>
#include <mutex>
#include <string>
#include <vector>

#include "sync/LineListFile.h"

struct RecentBook {
  std::string path;
  std::string title;
  std::string author;
  std::string coverBmpPath;
  // Where the reading stopped, as text for a book card, for a book that names its places; empty
  // otherwise. Filled in by the screen that shows the card, not stored.
  std::string place;
};

// The books that were opened, most recent first. They are kept in a file on the card, a line a
// book, and read a line at a time: the list takes the memory of one line however many books it has.
//
// A book is one file, except in a folder that says how its places are named (see
// util/ReadingDisplay.h): there the whole folder is one book, listed with the file opened last.
class RecentBooksStore {
 private:
  RecentBooksStore() = default;
  ~RecentBooksStore() = default;

  // Keeps the count and the place reading goes on from in step with the file, between tasks.
  std::mutex mutex;
  int count = 0;
  // Where the book last read begins in the file, so that reading the books in order reads the file once.
  int rankReadLast = 0;
  size_t offsetReadLast = 0;
  // Stays open from one reading of a book to the next; closed while the list is written anew.
  LineReader listReader;

  void makeListFromEarlierList();
  void takeCountOfListWrittenAnew(int linesWritten);

 public:
  RecentBooksStore(const RecentBooksStore&) = delete;
  RecentBooksStore& operator=(const RecentBooksStore&) = delete;

  static RecentBooksStore& getInstance() {
    static RecentBooksStore instance;
    return instance;
  }

  // Counts the books of the list. When there is no list yet but the one an earlier version kept,
  // the list is made from that one first, and that one removed.
  void makeListFromEarlierListWhenAbsentAndCountBooks();

  // Add a book to the recent list (moves to front if already exists)
  void addBook(const std::string& path, const std::string& title, const std::string& author,
               const std::string& coverBmpPath);

  void updateBook(const std::string& path, const std::string& title, const std::string& author,
                  const std::string& coverBmpPath);

  // Remove the entry whose path matches (used when a book is removed from recents or finished/read).
  // Returns true if an entry was found and removed (no-op + false otherwise).
  // Persistence is best-effort: a failed save is logged, not reflected in the return.
  bool removeByPath(const std::string& path);

  // Repoint an entry's path (and coverBmpPath, if it lived under the old cache dir) after the
  // backing file and cache dir were moved on disk. No-op if no entry matches oldPath.
  // Persists on success. Keeps the entry's list position (does not reorder).
  void updatePath(const std::string& oldPath, const std::string& newPath, const std::string& oldCachePath,
                  const std::string& newCachePath);

  // True if the book's backing file is no longer present on the SD card.
  static bool isMissing(const RecentBook& book);

  // Remove entries whose backing file is no longer on the SD card, and write the list anew when
  // there were any. Returns true if any entry was removed.
  bool pruneMissing();

  // The book at `rank`, 0 being the most recent. False when there is none there or the card could
  // not be read.
  bool readBookAt(int rank, RecentBook& out);

  // Get the count of recent books
  int getCount() const { return count; }
};

// Helper macro to access recent books store
#define RECENT_BOOKS RecentBooksStore::getInstance()
