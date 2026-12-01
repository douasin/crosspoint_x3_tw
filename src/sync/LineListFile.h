#pragma once

#include <HalStorage.h>

#include <string>
#include <string_view>

// Lists kept as text files on the card, one record a line, worked on a line at a time: a list of any
// length takes the memory of one line.

// Reads a text file a line at a time.
class LineReader {
 public:
  LineReader() = default;
  LineReader(const LineReader&) = delete;
  LineReader& operator=(const LineReader&) = delete;
  ~LineReader() { close(); }

  // False when the file does not exist or cannot be opened.
  bool open(const std::string& path) {
    close();
    if (!Storage.exists(path.c_str()) || !Storage.openFileForRead("LINES", path, file_)) return false;
    opened_ = true;
    length_ = 0;
    at_ = 0;
    offset_ = 0;
    return true;
  }

  size_t fileSize() { return file_.fileSize(); }

  // How many bytes into the file the next line to be read begins.
  size_t offsetOfNextLine() const { return offset_; }

  // Reading goes on from `offset` bytes into the file, which has to be where a line begins.
  void seekToLineAt(const size_t offset) {
    file_.seek(offset);
    length_ = 0;
    at_ = 0;
    offset_ = offset;
  }

  void close() {
    if (opened_) file_.close();
    opened_ = false;
  }

  bool isOpen() const { return opened_; }

  // The next line that is not empty, without its line end. False at the end of the file.
  bool readNextLine(std::string& line) {
    line.clear();
    if (!opened_) return false;
    while (true) {
      if (at_ == length_) {
        length_ = file_.read(buffer_, sizeof(buffer_));
        at_ = 0;
        if (length_ <= 0) {
          length_ = 0;
          return !line.empty();
        }
      }
      const char c = buffer_[at_++];
      offset_++;
      if (c == '\n') {
        if (!line.empty()) return true;
        continue;
      }
      if (c != '\r') line += c;
    }
  }

  void rewind() {
    if (!opened_) return;
    seekToLineAt(0);
  }

 private:
  HalFile file_;
  bool opened_ = false;
  char buffer_[256];
  int length_ = 0;
  int at_ = 0;
  size_t offset_ = 0;
};

// Finds the line of a path in a list. It looks on from where the last find stopped, around the end of
// the file and back to that place, so finding the paths in the order the list has them reads the list
// once in all.
class PathLineFinder {
 public:
  // The path a line is about; empty for a line of another kind.
  using PathOfLine = std::string_view (*)(std::string_view line);

  // False when the file does not exist; every find then finds nothing.
  bool open(const std::string& path, const PathOfLine pathOfLine) {
    pathOfLine_ = pathOfLine;
    lineIndex_ = 0;
    return reader_.open(path);
  }

  bool find(const std::string& path, std::string& line) {
    if (!reader_.isOpen()) return false;
    const int startedAt = lineIndex_;
    bool wrapped = false;
    while (true) {
      if (wrapped && lineIndex_ == startedAt) return false;
      if (!reader_.readNextLine(line)) {
        if (wrapped || startedAt == 0) return false;
        reader_.rewind();
        lineIndex_ = 0;
        wrapped = true;
        continue;
      }
      lineIndex_++;
      if (pathOfLine_(line) == path) return true;
    }
  }

 private:
  LineReader reader_;
  PathOfLine pathOfLine_ = nullptr;
  int lineIndex_ = 0;
};
