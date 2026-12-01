#pragma once

#include <LibraryIndexFile.h>

#include <cstdint>
#include <string>
#include <vector>

// The indexed books arranged by the folder they sit in: a folder holding
// several book files is one entry that opens into its files, in file-name
// order; a file alone in its folder, or directly in the card's root, is an
// entry of its own.
//
// Entries with a recently opened file come first, most recent first; the rest
// follow by name.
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
    uint8_t recentRank = NOT_RECENT;
  };

  struct File {
    // File name on the card, with its extension.
    std::string name;
  };

  static constexpr uint8_t NOT_RECENT = 0xFF;

  // Reads every record of `index` once and builds the entries. Closes any open folder.
  void loadEntries(library::LibraryIndexFile& index);

  int entryCount() const { return static_cast<int>(entries_.size()); }
  const Entry& entry(const int position) const { return entries_[static_cast<size_t>(position)]; }
  bool isFolder(const int position) const { return entry(position).fileCount > 1; }

  // Loads the files of the folder entry at `position`, sorted by name.
  void openFolder(library::LibraryIndexFile& index, int position);
  void closeFolder();
  bool isFolderOpen() const { return openEntry_ >= 0; }
  int openEntryPosition() const { return openEntry_; }
  const Entry& openFolderEntry() const { return entry(openEntry_); }
  int fileCount() const { return static_cast<int>(files_.size()); }
  const File& file(const int position) const { return files_[static_cast<size_t>(position)]; }
  std::string filePath(int position) const;
  // Position of the folder's most recently opened file among its files, or 0 when none was opened.
  int recentFilePosition() const;

  // What the list shows right now: the files of the open folder, or the entries.
  int rowCount() const { return isFolderOpen() ? fileCount() : entryCount(); }

  // A file name without its extension.
  static std::string withoutExtension(const std::string& fileName);

 private:
  std::vector<Entry> entries_;
  std::vector<File> files_;
  int openEntry_ = -1;
};
