#include "FixedSleepImage.h"

#include <HalStorage.h>
#include <Logging.h>

namespace fixed_sleep_image {

namespace {
// Holds the path and nothing else.
constexpr char FILE_PATH[] = "/.crosspoint/fixed_sleep_image.txt";
constexpr size_t MAX_FILE_BYTES = 512;
}  // namespace

std::string path() {
  std::string text;
  if (!Storage.exists(FILE_PATH) || !Storage.readFileToString("FSI", FILE_PATH, MAX_FILE_BYTES, text)) return {};
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
  if (text.empty() || !Storage.exists(text.c_str())) return {};
  return text;
}

bool setPath(const std::string& imagePath) {
  if (imagePath.empty()) return !Storage.exists(FILE_PATH) || Storage.remove(FILE_PATH);
  if (Storage.writeFile(FILE_PATH, String(imagePath.c_str()))) return true;
  LOG_ERR("FSI", "Could not write %s", FILE_PATH);
  return false;
}

}  // namespace fixed_sleep_image
