#include "ReadingLog.h"

#include <HalStorage.h>
#include <Logging.h>

#include <esp_random.h>

#include <algorithm>
#include <cstdio>
#include <mutex>
#include <vector>

namespace {

constexpr size_t MAX_GAPS = 256;
constexpr uint32_t APPEND_INTERVAL_MS = 5UL * 60UL * 1000UL;
constexpr uint32_t MAX_GAP_SECONDS = UINT16_MAX;

// Pages are shown by the render task and a stretch is ended by the main task.
std::mutex stretchMutex;

// The stretch in memory. `startEpoch` is 0 when there is none.
struct Stretch {
  std::string bookPath;
  int64_t startEpoch = 0;
  // millis() at the stretch's first page, and at its last page so far.
  uint32_t startMs = 0;
  uint32_t lastPageMs = 0;
  std::vector<uint16_t> gaps;
};
Stretch stretch;

constexpr char ID_LINE_START[] = "I ";
constexpr size_t ID_LENGTH = 8;
constexpr char REWRITTEN_LOG_PATH[] = "/.crosspoint/reading_log.txt.tmp";

// An id line, line end included, with an id not used before.
std::string newIdLine() {
  char line[sizeof(ID_LINE_START) + ID_LENGTH + 1];
  snprintf(line, sizeof(line), "%s%08lx\n", ID_LINE_START, static_cast<unsigned long>(esp_random()));
  return line;
}

// The id in `firstBytes`, the bytes a file begins with; empty when they are not an id line.
std::string idOfFirstLine(const std::string& firstBytes) {
  const size_t idLineLength = sizeof(ID_LINE_START) - 1 + ID_LENGTH;
  if (firstBytes.size() <= idLineLength || firstBytes.rfind(ID_LINE_START, 0) != 0 || firstBytes[idLineLength] != '\n') {
    return "";
  }
  const std::string id = firstBytes.substr(sizeof(ID_LINE_START) - 1, ID_LENGTH);
  return id.find_first_not_of("0123456789abcdef") == std::string::npos ? id : "";
}

// Appends the stretch in memory to the log when it has at least one gap; a stretch of a single page
// says nothing about time and is dropped.
void appendStretchToLog() {
  if (stretch.startEpoch == 0 || stretch.gaps.empty()) return;
  std::string line = std::to_string(static_cast<long long>(stretch.startEpoch)) + " ";
  for (size_t i = 0; i < stretch.gaps.size(); ++i) {
    if (i > 0) line += ',';
    line += std::to_string(stretch.gaps[i]);
  }
  line += " ";
  line += stretch.bookPath.c_str() + (stretch.bookPath.rfind('/', 0) == 0 ? 1 : 0);
  line += "\n";
  HalFile file = Storage.open(reading_log::LOG_PATH, O_WRONLY | O_CREAT | O_APPEND);
  if (file.isOpen() && file.fileSize() == 0) line.insert(0, newIdLine());
  if (!file.isOpen() || file.write(line.data(), line.size()) != line.size()) {
    LOG_ERR("RLOG", "Could not append a stretch of %u gaps", static_cast<unsigned>(stretch.gaps.size()));
  }
  if (file.isOpen()) file.close();
}

// The Unix time of the stretch's last page.
int64_t epochOfLastPage() {
  int64_t epoch = stretch.startEpoch;
  for (const uint16_t gap : stretch.gaps) epoch += gap;
  return epoch;
}

void beginStretch(const std::string& bookPath, const uint32_t nowMs, const int64_t startEpoch) {
  stretch.bookPath = bookPath;
  stretch.startEpoch = startEpoch;
  stretch.startMs = nowMs;
  stretch.lastPageMs = nowMs;
  stretch.gaps.clear();
}

}  // namespace

void reading_log::notePageShown(const std::string& bookPath, const uint32_t nowMs, const int64_t nowEpoch) {
  std::lock_guard<std::mutex> lock(stretchMutex);
  if (stretch.startEpoch == 0 || stretch.bookPath != bookPath) {
    appendStretchToLog();
    beginStretch(bookPath, nowMs, nowEpoch);
    return;
  }
  const uint32_t gapSeconds = std::min((nowMs - stretch.lastPageMs) / 1000UL, static_cast<unsigned long>(MAX_GAP_SECONDS));
  stretch.gaps.push_back(static_cast<uint16_t>(gapSeconds));
  // Whole seconds only: the part of a second left over stays with the next gap.
  stretch.lastPageMs += gapSeconds * 1000UL;
  if (stretch.gaps.size() < MAX_GAPS && nowMs - stretch.startMs < APPEND_INTERVAL_MS) return;
  appendStretchToLog();
  beginStretch(bookPath, stretch.lastPageMs, epochOfLastPage());
}

void reading_log::endStretchAndAppendToLog() {
  std::lock_guard<std::mutex> lock(stretchMutex);
  appendStretchToLog();
  stretch.startEpoch = 0;
  stretch.gaps.clear();
}

bool reading_log::readLogIdOrRewriteLogWithNewId(std::string& id) {
  std::lock_guard<std::mutex> lock(stretchMutex);
  HalFile log;
  if (!Storage.exists(LOG_PATH) || !Storage.openFileForRead("RLOG", LOG_PATH, log)) return false;
  char buffer[256];
  int length = log.read(buffer, sizeof(buffer));
  id = idOfFirstLine(std::string(buffer, length > 0 ? static_cast<size_t>(length) : 0));
  if (!id.empty()) {
    log.close();
    return true;
  }
  const std::string idLine = newIdLine();
  HalFile rewritten;
  bool written = Storage.openFileForWrite("RLOG", REWRITTEN_LOG_PATH, rewritten) &&
                 rewritten.write(idLine.data(), idLine.size()) == idLine.size();
  while (written && length > 0) {
    written = rewritten.write(buffer, static_cast<size_t>(length)) == static_cast<size_t>(length);
    length = log.read(buffer, sizeof(buffer));
  }
  if (rewritten.isOpen()) rewritten.close();
  log.close();
  if (!written || !Storage.replaceFile(REWRITTEN_LOG_PATH, LOG_PATH)) {
    Storage.remove(REWRITTEN_LOG_PATH);
    LOG_ERR("RLOG", "Could not write the log anew with an id line");
    return false;
  }
  id = idOfFirstLine(idLine);
  LOG_INF("RLOG", "Log had no id line: written anew with one");
  return true;
}
