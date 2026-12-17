#pragma once

#include <CardUint16List.h>
#include <HalStorage.h>
#include <LibraryIndexFile.h>

#include <cstdint>
#include <string>
#include <vector>

class FixedRecordCardSorter;

// The indexed books arranged by the folder they sit in: a folder holding
// several book files is one entry that opens into its files, in file-name
// order; a file alone in its folder, or directly in the card's root, is an
// entry of its own.
//
// Entries with a recently opened file come first, most recent first; the rest
// follow by name.
//
// The entries are not held in memory. They are kept in a file on the card, sorted by name, made
// anew whenever the index has changed; what is drawn is read from it a row at a time. The places
// of the recently opened books' entries are lists on the card too. In memory stay the files of the
// one folder that is open.
class LibraryBookShelf {
 public:
  struct Entry {
    // Shown for the entry: the folder's own name, or the file's name without its extension.
    std::string name;
    // The folder for a folder entry; the file itself for a single file.
    std::string path;
    uint16_t fileCount = 1;
    // Name, without extension, of the most recently opened file in the folder; empty when none was.
    std::string recentFile;
    // Place of that file among the recently opened books; NOT_RECENT when none was.
    uint16_t recentRank = NOT_RECENT;
  };

  struct File {
    // File name on the card, with its extension.
    std::string name;
  };

  static constexpr uint16_t NOT_RECENT = 0xFFFF;

  // Makes the shelf file anew when the one on the card was not made from `index` as it is now,
  // opens it, and finds the entries of the recently opened books. Closes any open folder.
  // `index` must stay where it is, and open, for as long as entries are asked for.
  void writeShelfFileWhenIndexChangedAndFindRecentEntries(library::LibraryIndexFile& index);

  int entryCount() const { return entryCount_; }
  // The entry shown at `position`; an empty one when the card could not be read.
  Entry entry(int position);
  bool isFolder(int position);

  // Loads the files of the folder entry at `position`, sorted by name.
  void openFolder(library::LibraryIndexFile& index, int position);
  void closeFolder();
  bool isFolderOpen() const { return openEntry_ >= 0; }
  int openEntryPosition() const { return openEntry_; }
  const Entry& openFolderEntry() const { return openFolderEntry_; }
  int fileCount() const { return static_cast<int>(files_.size()); }
  const File& file(const int position) const { return files_[static_cast<size_t>(position)]; }
  std::string filePath(int position) const;
  // Position of the folder's most recently opened file among its files, or 0 when none was opened.
  int recentFilePosition() const;

  // What the list shows right now: the files of the open folder, or the entries.
  int rowCount() const { return isFolderOpen() ? fileCount() : entryCount(); }

  // A file name without its extension.
  static std::string withoutExtension(const std::string& fileName);

  // One entry as the shelf file holds it.
  struct StoredEntry {
    // The first bytes of the entry's name, zero-filled: what the entries are sorted by.
    char nameStart[24];
    uint16_t folderId;
    uint16_t fileCount;
    // A book file of the entry: the one file, or any file of the folder.
    uint16_t fileOrdinal;
    uint16_t unused;
  };

 private:
  bool isShelfFileOfIndex(uint32_t indexFingerprint, uint32_t indexSize);
  bool writeShelfFile(uint32_t indexFingerprint, uint32_t indexSize);
  void findRecentEntries();
  bool writeRecentEntryLists();
  bool addEntriesOfRecentBooksToSorter(int firstRank, size_t bookCount, FixedRecordCardSorter& sorter);
  bool readStoredEntry(uint16_t filePosition, StoredEntry& out);
  uint16_t filePositionOfRow(int row) const;
  Entry entryOf(const StoredEntry& stored);

  library::LibraryIndexFile* index_ = nullptr;
  HalFile shelfFile_;
  uint16_t entryCount_ = 0;
  // The entries of the recently opened books, most recent first: where each sits in the shelf
  // file, and the place among the recently opened books of the book that was opened.
  uint16_t recentCount_ = 0;
  CardUint16List recentFilePositions_{"/.crosspoint/library.shelf.recent"};
  CardUint16List recentRanks_{"/.crosspoint/library.shelf.ranks"};
  // Where those entries sit in the shelf file once more, in ascending order.
  CardUint16List recentFilePositionsAscending_{"/.crosspoint/library.shelf.skipped"};
  std::vector<File> files_;
  int openEntry_ = -1;
  Entry openFolderEntry_;
};
