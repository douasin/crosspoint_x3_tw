#pragma once

// Sorts records of one fixed size into a file on the card, holding only one run of them in memory
// however many there are: records are collected RECORDS_PER_RUN at a time, each run is sorted and
// appended to a run file, and the runs are then merged, MERGE_FAN_IN of them at a time, into runs
// that many times as long in a second run file, over and over until MERGE_FAN_IN runs or fewer are
// left; those are merged into the output file. Records that sort equal keep the order they were
// added in.
//
// Memory: one buffer of RECORDS_PER_RUN + 1 records for as long as the sorter lives, and nothing
// more for any number of records: while merging, the buffer is shared out as one block of records
// for each run being read and one for the output. Card: the two run files, each as large as the
// records together at most, removed once the output is written. Each merge reads and writes every
// record once; there is one merge for each power of MERGE_FAN_IN in the number of runs.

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
  // How many runs are merged into one at a time.
  static constexpr size_t MERGE_FAN_IN = 7;

  // `runFilePath` is where the runs are kept until the output is written; the second run file is
  // beside it, under the same name with ".merged" added.
  FixedRecordCardSorter(size_t recordSize, IsBefore isBefore, std::string runFilePath);
  ~FixedRecordCardSorter();
  FixedRecordCardSorter(const FixedRecordCardSorter&) = delete;
  FixedRecordCardSorter& operator=(const FixedRecordCardSorter&) = delete;

  // False when the memory for a run could not be had; nothing else may then be called.
  bool isReady() const { return static_cast<bool>(run); }

  // Takes a copy of the record. When that fills the run in memory, the run is sorted and written
  // to the run file. False when the card could not be written.
  bool addRecordAndWriteRunWhenFull(const void* record);

  // Appends every record, in order, to `output` at its current position, and removes the run
  // files. `output` stays open. False when the card could not be read or written; the run files
  // are removed either way. The sorter takes no more records afterwards.
  bool writeSortedRecordsAndRemoveRunFile(HalFile& output);

  uint32_t recordCount() const { return totalRecords; }

 private:
  void sortRunInMemory();
  bool sortRunInMemoryAndAppendItToRunFile();
  bool mergeRunsIntoLongerRunsUntilFewAndMergeThoseInto(HalFile& output);
  bool mergeRunsInto(HalFile& input, uint32_t recordsPerRun, uint32_t firstRun, uint32_t runCount, HalFile& output);

  // The share of the buffer each run being merged, and the output, has.
  static constexpr size_t RECORDS_PER_BLOCK = RECORDS_PER_RUN / (MERGE_FAN_IN + 1);

  const size_t recordSize;
  const IsBefore isBefore;
  const std::string runFilePath;
  const std::string mergedRunFilePath;
  std::unique_ptr<uint8_t[]> run;
  size_t recordsInRun = 0;
  uint32_t runsWritten = 0;
  uint32_t totalRecords = 0;
  HalFile runFile;
};
