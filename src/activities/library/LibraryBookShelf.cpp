#include "LibraryBookShelf.h"

#include <Logging.h>

#include <algorithm>

#include "RecentBooksStore.h"
#include "util/ReadingDisplay.h"

namespace {
// "/a/b/c.epub" -> folder "/a/b", file "c.epub"; a file in the root has an empty folder.
void splitPath(const std::string& path, std::string& folder, std::string& file) {
  const size_t slash = path.find_last_of('/');
  if (slash == std::string::npos) {
    folder.clear();
    file = path;
    return;
  }
  folder = path.substr(0, slash);
  file = path.substr(slash + 1);
}
}  // namespace

std::string LibraryBookShelf::withoutExtension(const std::string& fileName) {
  const size_t dot = fileName.find_last_of('.');
  return dot == std::string::npos || dot == 0 ? fileName : fileName.substr(0, dot);
}

void LibraryBookShelf::loadEntries(library::LibraryIndexFile& index) {
  closeFolder();
  entries_.clear();
  // A folder met while reading the index: how many book files it holds, and the first of them.
  struct FoundFolder {
    std::string folder;
    std::string firstFilePath;
    uint16_t fileCount;
  };
  std::vector<FoundFolder> found;
  std::string path;
  std::string folder;
  std::string file;
  const uint16_t total = index.bookCount();
  for (uint16_t ordinal = 0; ordinal < total; ++ordinal) {
    library::ClixRecord record{};
    if (!index.readRecord(ordinal, record) || !index.readPath(record, path)) continue;
    splitPath(path, folder, file);
    // Files in the root never group: the root is not a book.
    const auto known = folder.empty() ? found.end()
                                      : std::find_if(found.begin(), found.end(), [&folder](const FoundFolder& entry) {
                                          return entry.folder == folder;
                                        });
    if (known != found.end()) {
      known->fileCount++;
      continue;
    }
    found.push_back(FoundFolder{folder, path, 1});
  }

  // A folder with several files is an entry named after the folder; anything else is its one file.
  // The one file of a folder that is itself a book (it says how its places are named, see
  // util/ReadingDisplay.h) goes by the folder's name too.
  entries_.reserve(found.size());
  const unsigned long namingStartedAt = millis();
  for (const auto& folderFound : found) {
    Entry entry;
    entry.fileCount = folderFound.fileCount;
    splitPath(folderFound.fileCount > 1 ? folderFound.folder : folderFound.firstFilePath, folder, file);
    entry.name = folderFound.fileCount > 1 ? file : withoutExtension(file);
    entry.path = folderFound.fileCount > 1 ? folderFound.folder : folderFound.firstFilePath;
    if (folderFound.fileCount == 1 &&
        reading_display::kindOfBookAt(folderFound.firstFilePath) != reading_display::Kind::None) {
      splitPath(folderFound.folder, folder, file);
      entry.name = file;
    }
    entries_.push_back(std::move(entry));
  }
  LOG_DBG("LIB", "shelf entries named in %lu ms", millis() - namingStartedAt);

  // Which entries hold a recently opened book, and which file of theirs it was.
  const auto& recentBooks = RECENT_BOOKS.getBooks();
  for (size_t rank = 0; rank < recentBooks.size() && rank < NOT_RECENT; ++rank) {
    splitPath(recentBooks[rank].path, folder, file);
    for (auto& entry : entries_) {
      if (entry.recentRank != NOT_RECENT) continue;
      const bool holdsIt = entry.fileCount > 1 ? entry.path == folder : entry.path == recentBooks[rank].path;
      if (!holdsIt) continue;
      entry.recentRank = static_cast<uint8_t>(rank);
      entry.recentFile = withoutExtension(file);
    }
  }

  std::sort(entries_.begin(), entries_.end(), [](const Entry& a, const Entry& b) {
    if (a.recentRank != b.recentRank) return a.recentRank < b.recentRank;
    return a.name < b.name;
  });
  LOG_DBG("LIB", "book shelf: %u entries from %u books", static_cast<unsigned>(entries_.size()),
          static_cast<unsigned>(total));
}

void LibraryBookShelf::openFolder(library::LibraryIndexFile& index, const int position) {
  files_.clear();
  openEntry_ = position;
  const std::string& wantedFolder = entry(position).path;
  std::string path;
  std::string folder;
  std::string file;
  const uint16_t total = index.bookCount();
  for (uint16_t ordinal = 0; ordinal < total; ++ordinal) {
    library::ClixRecord record{};
    if (!index.readRecord(ordinal, record) || !index.readPath(record, path)) continue;
    splitPath(path, folder, file);
    if (folder == wantedFolder) files_.push_back(File{file});
  }
  std::sort(files_.begin(), files_.end(), [](const File& a, const File& b) { return a.name < b.name; });
}

void LibraryBookShelf::closeFolder() {
  openEntry_ = -1;
  files_.clear();
  files_.shrink_to_fit();
}

std::string LibraryBookShelf::filePath(const int position) const {
  return openFolderEntry().path + "/" + file(position).name;
}

int LibraryBookShelf::recentFilePosition() const {
  const std::string& recentFile = openFolderEntry().recentFile;
  if (recentFile.empty()) return 0;
  for (int position = 0; position < fileCount(); ++position) {
    if (withoutExtension(file(position).name) == recentFile) return position;
  }
  return 0;
}
