#include "CardUint16List.h"

#include <algorithm>
#include <utility>

CardUint16List::CardUint16List(std::string path) : path(std::move(path)) {}

CardUint16List::~CardUint16List() { clear(); }

void CardUint16List::clear() {
  if (file) file.close();
  if (storedCount > 0 || ioFailed) {
    if (Storage.exists(path.c_str())) Storage.remove(path.c_str());
  }
  windowFirst = 0;
  windowCount = 0;
  storedCount = 0;
  valueCount = 0;
  ioFailed = false;
}

bool CardUint16List::writeWindowToFile() {
  if (!file && !Storage.openFileForWrite("CUL", path, file)) return false;
  const size_t byteCount = windowCount * sizeof(uint16_t);
  if (!file.seek(storedCount * sizeof(uint16_t)) || file.write(window, byteCount) != byteCount) return false;
  storedCount += windowCount;
  windowFirst = storedCount;
  windowCount = 0;
  return true;
}

bool CardUint16List::append(const uint16_t value) {
  if (ioFailed) return false;
  if (windowCount == WINDOW_VALUES && !writeWindowToFile()) {
    ioFailed = true;
    return false;
  }
  window[windowCount++] = value;
  valueCount++;
  return true;
}

bool CardUint16List::finishAppending() {
  if (ioFailed) return false;
  // A list that never filled the window stays in memory as the window from position 0.
  if (storedCount == 0) return true;
  if (windowCount > 0 && !writeWindowToFile()) {
    ioFailed = true;
    return false;
  }
  windowCount = 0;
  return true;
}

uint16_t CardUint16List::valueAt(const uint32_t position) const {
  if (position < windowFirst || position >= windowFirst + windowCount) {
    const uint32_t first = position - position % WINDOW_VALUES;
    const uint32_t readCount = std::min<uint32_t>(WINDOW_VALUES, valueCount - first);
    const size_t byteCount = readCount * sizeof(uint16_t);
    windowCount = 0;
    if (!file.seek(first * sizeof(uint16_t)) || file.read(window, byteCount) != static_cast<int>(byteCount)) {
      return 0;
    }
    windowFirst = first;
    windowCount = readCount;
  }
  return window[position - windowFirst];
}

uint32_t CardUint16List::missingNumberAt(const uint32_t place) const {
  // A value less its position is how many missing numbers lie below it, which never falls along
  // the list. The values with at most `place` of them are the ones below the number looked for.
  uint32_t low = 0;
  uint32_t high = valueCount;
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    if (valueAt(middle) - middle <= place) {
      low = middle + 1;
    } else {
      high = middle;
    }
  }
  return place + low;
}
