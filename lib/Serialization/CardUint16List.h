#pragma once

// A list of 16-bit values, appended once and then read by position. Only WINDOW_VALUES of them are
// in memory however long the list is: the rest are in a file on the card. A list no longer than
// the window never touches the card.
//
// Use: clear(), append() each value, finishAppending(), then valueAt().

#include <HalStorage.h>

#include <cstdint>
#include <string>

class CardUint16List {
 public:
  static constexpr uint32_t WINDOW_VALUES = 64;

  // `path` is where the values beyond the window are kept. The file is removed on destruction.
  explicit CardUint16List(std::string path);
  ~CardUint16List();
  CardUint16List(const CardUint16List&) = delete;
  CardUint16List& operator=(const CardUint16List&) = delete;

  // Empties the list.
  void clear();
  // False when the card could not be written; the list then stays unusable until clear().
  bool append(uint16_t value);
  // Ends the appending so the values can be read. False when the card could not be written.
  bool finishAppending();

  uint32_t count() const { return valueCount; }
  // The value at `position`, which must be below count(). 0 when the card could not be read.
  uint16_t valueAt(uint32_t position) const;
  // For a list in ascending order without repeats: of the numbers 0, 1, 2 and so on that the list
  // does not hold, the one at `place`, counted from 0.
  uint32_t missingNumberAt(uint32_t place) const;

 private:
  bool writeWindowToFile();

  const std::string path;
  mutable HalFile file;
  // While appending: the values not yet written. Afterwards: the values from windowFirst on.
  mutable uint16_t window[WINDOW_VALUES];
  mutable uint32_t windowFirst = 0;
  mutable uint32_t windowCount = 0;
  uint32_t storedCount = 0;  // values in the file
  uint32_t valueCount = 0;
  bool ioFailed = false;
};
