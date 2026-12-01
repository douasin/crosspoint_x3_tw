#pragma once

#include <string>

// Saved reading percentage, or -1 when unavailable. Never builds reading caches.
int loadBookProgress(const std::string& path);

// The saved reading place of a book whose folder names its places (util/ReadingDisplay.h), as text
// for a book card: its chapter, or its volume and chapter. Empty for any other book, and when no
// place is saved. Never builds reading caches.
std::string loadBookPlace(const std::string& path);

// The name of the folder a book sits in: the name of a book that is spread over the files of a folder.
std::string folderNameOfBookAt(const std::string& path);
