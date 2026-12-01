#include "ReadingDisplay.h"

#include <HalStorage.h>
#include <Logging.h>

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
