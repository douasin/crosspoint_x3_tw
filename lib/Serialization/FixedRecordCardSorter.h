#pragma once

// Sorts records of one fixed size into a file on the card, holding only one run of them in memory
// however many there are: records are collected RECORDS_PER_RUN at a time, each run is sorted and
// appended to a run file, and the runs are then merged into the output file.
//
// Memory: one buffer of RECORDS_PER_RUN + 1 records for as long as the sorter lives, plus one
// record per run while merging. Card: the run file, removed once the output is written.

#include <HalStorage.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

class FixedRecordCardSorter {
 public:
  // True when the record at `a` sorts before the one at `b`. Must be a strict weak ordering.
  using IsBefore = bool (*)(const void* a, const void* b);

  static constexpr size_t RECORDS_PER_RUN = 256;
  // More records than MAX_RUNS runs hold are refused.
  static constexpr size_t MAX_RUNS = 32;

  // `runFilePath` is where the runs are kept until the output is written.
  FixedRecordCardSorter(size_t recordSize, IsBefore isBefore, std::string runFilePath);
  ~FixedRecordCardSorter();
  FixedRecordCardSorter(const FixedRecordCardSorter&) = delete;
  FixedRecordCardSorter& operator=(const FixedRecordCardSorter&) = delete;

  // False when the memory for a run could not be had; nothing else may then be called.
  bool isReady() const { return static_cast<bool>(run); }

  // Takes a copy of the record. When that fills the run in memory, the run is sorted and written
  // to the run file. False when the card could not be written or there are too many records.
  bool addRecordAndWriteRunWhenFull(const void* record);

  // Appends every record, in order, to `output` at its current position, and removes the run
  // file. `output` stays open. False when the card could not be read or written; the run file is
  // removed either way. The sorter takes no more records afterwards.
  bool writeSortedRecordsAndRemoveRunFile(HalFile& output);

  uint32_t recordCount() const { return totalRecords; }

 private:
  void sortRunInMemory();
  bool sortRunInMemoryAndAppendItToRunFile();
  bool mergeRunsInto(HalFile& output);

  const size_t recordSize;
  const IsBefore isBefore;
  const std::string runFilePath;
  std::unique_ptr<uint8_t[]> run;
  size_t recordsInRun = 0;
  uint32_t runsWritten = 0;
  uint32_t totalRecords = 0;
  HalFile runFile;
};
