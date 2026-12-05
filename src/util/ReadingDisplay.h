#pragma once

#include <string>

// How the reader names the place in a book that is spread over the files of a folder. The folder
// says so itself, in a one-line text file; a folder without the file has no such naming and the
// reader shows its usual page count and percentage.
namespace reading_display {

// Name of the file in the book's folder.
constexpr char FILE_NAME[] = ".reading_display";

enum class Kind {
  // No file, or a value this firmware does not know.
  None,
  // "chapter": chapters are numbered through the whole folder. A file named "<first>_<last>" starts
  // with chapter <first>.
  Chapter,
  // "volume_chapter": a file is a volume, numbered by the number its name starts with; chapters are
  // counted within the volume, from 1.
  VolumeChapter,
};

// The naming the folder of the book at `bookPath` asks for.
Kind kindOfBookAt(const std::string& bookPath);

// The number the file name of `bookPath` starts with, or 0 when it starts with none:
// "/a/1231_1260.epub" gives 1231, "/a/03_name.epub" gives 3.
int leadingNumberOfFileAt(const std::string& bookPath);

// What a chapter title calls its chapter, taken as written from the start of the title: "第三章"
// of "第三章　某某", or a name such as "序章", "終章", "後記" that a title begins with. Empty when the
// title begins with neither, so that the caller falls back on counting.
std::string chapterLabelAtStartOf(const std::string& title);

// Writes `value` as the naming of the folder at `folderPath`; an empty value removes the file.
void storeForFolder(const std::string& folderPath, const std::string& value);

}  // namespace reading_display
