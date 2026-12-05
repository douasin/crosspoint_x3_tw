#include "ReadingDisplay.h"

#include <HalStorage.h>
#include <Logging.h>

#include <algorithm>
#include <cstring>

namespace reading_display {

namespace {
constexpr size_t MAX_FILE_BYTES = 64;

std::string filePathIn(const std::string& folderPath) { return folderPath + "/" + FILE_NAME; }

// The file's one line, without its line end; empty when there is no file.
std::string readValueIn(const std::string& folderPath) {
  const std::string path = filePathIn(folderPath);
  std::string text;
  if (!Storage.exists(path.c_str()) || !Storage.readFileToString("RDSP", path, MAX_FILE_BYTES, text)) return {};
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.pop_back();
  return text;
}
}  // namespace

Kind kindOfBookAt(const std::string& bookPath) {
  const size_t slash = bookPath.find_last_of('/');
  if (slash == std::string::npos || slash == 0) return Kind::None;
  const std::string value = readValueIn(bookPath.substr(0, slash));
  if (value == "chapter") return Kind::Chapter;
  if (value == "volume_chapter") return Kind::VolumeChapter;
  return Kind::None;
}

int leadingNumberOfFileAt(const std::string& bookPath) {
  const size_t slash = bookPath.find_last_of('/');
  size_t at = slash == std::string::npos ? 0 : slash + 1;
  int number = 0;
  while (at < bookPath.size() && bookPath[at] >= '0' && bookPath[at] <= '9') {
    number = number * 10 + (bookPath[at] - '0');
    at++;
  }
  return number;
}

std::string chapterLabelAtStartOf(const std::string& title) {
  // "第" ... one of these: a numbered chapter. The number is kept as the title writes it.
  static constexpr const char* const COUNTERS[] = {"章", "話", "话", "回", "節", "节", "幕", "夜"};
  // How far after "第" the counter may come, in bytes: room for a number of seven characters.
  static constexpr size_t MAX_BYTES_TO_COUNTER = 21;
  static constexpr const char* const NAMES[] = {"序章", "序幕", "序曲", "楔子",   "最終章",     "終章",       "终章",
                                                "尾聲", "終幕", "後記", "后记",   "間章",       "间章",       "幕間",
                                                "幕间", "插圖", "插图", "番外",   "外傳",       "プロローグ", "エピローグ",
                                                "あとがき"};
  static constexpr char ORDINAL_MARK[] = "第";
  const size_t markLength = sizeof(ORDINAL_MARK) - 1;
  if (title.compare(0, markLength, ORDINAL_MARK) == 0) {
    size_t counterEnd = std::string::npos;
    for (const char* const counter : COUNTERS) {
      const size_t at = title.find(counter, markLength);
      if (at == std::string::npos || at > markLength + MAX_BYTES_TO_COUNTER) continue;
      counterEnd = std::min(counterEnd, at + strlen(counter));
    }
    if (counterEnd != std::string::npos) return title.substr(0, counterEnd);
  }
  for (const char* const name : NAMES) {
    if (title.compare(0, strlen(name), name) == 0) return name;
  }
  return {};
}

void storeForFolder(const std::string& folderPath, const std::string& value) {
  const std::string path = filePathIn(folderPath);
  if (value.empty()) {
    if (Storage.exists(path.c_str())) Storage.remove(path.c_str());
    return;
  }
  if (readValueIn(folderPath) == value) return;
  Storage.mkdir(folderPath.c_str());
  if (!Storage.writeFile(path.c_str(), String(value.c_str()))) {
    LOG_ERR("RDSP", "Could not write %s", path.c_str());
    return;
  }
  LOG_DBG("RDSP", "Stored \"%s\" as %s", value.c_str(), path.c_str());
}

}  // namespace reading_display
