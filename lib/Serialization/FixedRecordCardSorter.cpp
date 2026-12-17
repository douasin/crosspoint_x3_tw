#include "FixedRecordCardSorter.h"

#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <cstring>
#include <utility>

FixedRecordCardSorter::FixedRecordCardSorter(const size_t recordSize, const IsBefore isBefore, std::string runFilePath)
    : recordSize(recordSize),
      isBefore(isBefore),
      runFilePath(std::move(runFilePath)),
      mergedRunFilePath(this->runFilePath + ".merged"),
      // One record more than a run: the last slot is the record held aside while sorting.
      run(makeUniqueNoThrow<uint8_t[]>((RECORDS_PER_RUN + 1) * recordSize)) {}

FixedRecordCardSorter::~FixedRecordCardSorter() {
  if (!runFile.isOpen()) return;
  runFile.close();
  Storage.remove(runFilePath.c_str());
}

bool FixedRecordCardSorter::addRecordAndWriteRunWhenFull(const void* record) {
  // A full run that is still in memory could not be written: there is no room for the record.
  if (recordsInRun == RECORDS_PER_RUN) return false;
  memcpy(run.get() + recordsInRun * recordSize, record, recordSize);
  recordsInRun++;
  totalRecords++;
  if (recordsInRun < RECORDS_PER_RUN) return true;
  return sortRunInMemoryAndAppendItToRunFile();
}

// An insertion sort that finds each record's place by halving and makes room for it in one move:
// at most RECORDS_PER_RUN records, and no memory beyond the one record held aside. A record goes
// after the ones it sorts equal to, which keeps those in the order they were added.
void FixedRecordCardSorter::sortRunInMemory() {
  uint8_t* const records = run.get();
  uint8_t* const held = records + RECORDS_PER_RUN * recordSize;
  for (size_t i = 1; i < recordsInRun; i++) {
    memcpy(held, records + i * recordSize, recordSize);
    size_t low = 0;
    size_t high = i;
    while (low < high) {
      const size_t middle = low + (high - low) / 2;
      if (isBefore(held, records + middle * recordSize)) {
        high = middle;
      } else {
        low = middle + 1;
      }
    }
    memmove(records + (low + 1) * recordSize, records + low * recordSize, (i - low) * recordSize);
    memcpy(records + low * recordSize, held, recordSize);
  }
}

bool FixedRecordCardSorter::sortRunInMemoryAndAppendItToRunFile() {
  sortRunInMemory();
  if (!runFile.isOpen() && !Storage.openFileForWrite("SORT", runFilePath, runFile)) return false;
  const size_t runBytes = recordsInRun * recordSize;
  if (runFile.write(run.get(), runBytes) != runBytes) {
    LOG_ERR("SORT", "Cannot write a run to %s", runFilePath.c_str());
    return false;
  }
  runsWritten++;
  recordsInRun = 0;
  return true;
}

bool FixedRecordCardSorter::writeSortedRecordsAndRemoveRunFile(HalFile& output) {
  // Everything fitted in the one run in memory, which never went to the card.
  if (runsWritten == 0) {
    sortRunInMemory();
    const size_t bytes = recordsInRun * recordSize;
    return output.write(run.get(), bytes) == bytes;
  }
  bool merged = (recordsInRun == 0 || sortRunInMemoryAndAppendItToRunFile()) && runFile.sync();
  if (runFile.isOpen()) runFile.close();
  merged = merged && mergeRunsIntoLongerRunsUntilFewAndMergeThoseInto(output);
  Storage.remove(runFilePath.c_str());
  Storage.remove(mergedRunFilePath.c_str());
  return merged;
}

// The runs go back and forth between the two run files, MERGE_FAN_IN times as long and as many
// times fewer each time, until one merge takes them all: that one writes the output.
bool FixedRecordCardSorter::mergeRunsIntoLongerRunsUntilFewAndMergeThoseInto(HalFile& output) {
  const std::string* runsPath = &runFilePath;
  const std::string* longerRunsPath = &mergedRunFilePath;
  uint32_t recordsPerRun = RECORDS_PER_RUN;
  uint32_t runCount = runsWritten;
  HalFile runs;
  while (runCount > MERGE_FAN_IN) {
    HalFile longerRuns;
    Storage.remove(longerRunsPath->c_str());
    bool merged = Storage.openFileForRead("SORT", *runsPath, runs) &&
                  Storage.openFileForWrite("SORT", *longerRunsPath, longerRuns);
    for (uint32_t firstRun = 0; merged && firstRun < runCount; firstRun += MERGE_FAN_IN) {
      merged = mergeRunsInto(runs, recordsPerRun, firstRun, std::min<uint32_t>(MERGE_FAN_IN, runCount - firstRun),
                             longerRuns);
    }
    merged = merged && longerRuns.sync();
    if (runs.isOpen()) runs.close();
    if (longerRuns.isOpen()) longerRuns.close();
    if (!merged) return false;
    std::swap(runsPath, longerRunsPath);
    recordsPerRun *= MERGE_FAN_IN;
    runCount = (runCount + MERGE_FAN_IN - 1) / MERGE_FAN_IN;
  }
  const bool merged =
      Storage.openFileForRead("SORT", *runsPath, runs) && mergeRunsInto(runs, recordsPerRun, 0, runCount, output);
  if (runs.isOpen()) runs.close();
  return merged;
}

// Merges the `runCount` runs of `input` from `firstRun` on, each `recordsPerRun` records long but
// the last of the file, and appends the result to `output`. Each run is read a block of records at
// a time into its share of the buffer; the earliest record among the runs, the one of the earlier
// run when they sort equal, is written next. The last share of the buffer gathers the output.
bool FixedRecordCardSorter::mergeRunsInto(HalFile& input, const uint32_t recordsPerRun, const uint32_t firstRun,
                                          const uint32_t runCount, HalFile& output) {
  struct Cursor {
    uint32_t nextRecord;  // index in the file of the first record not read into the block yet
    uint32_t endRecord;
    size_t recordsInBlock;
    size_t placeInBlock;
  };
  Cursor cursors[MERGE_FAN_IN];
  const size_t blockBytes = RECORDS_PER_BLOCK * recordSize;
  const auto readNextBlockOf = [&](const uint32_t runIndex) {
    Cursor& cursor = cursors[runIndex];
    cursor.placeInBlock = 0;
    cursor.recordsInBlock = std::min<uint32_t>(RECORDS_PER_BLOCK, cursor.endRecord - cursor.nextRecord);
    if (cursor.recordsInBlock == 0) return true;
    const size_t bytes = cursor.recordsInBlock * recordSize;
    if (!input.seekSet(static_cast<size_t>(cursor.nextRecord) * recordSize) ||
        input.read(run.get() + runIndex * blockBytes, bytes) != static_cast<int>(bytes)) {
      LOG_ERR("SORT", "Cannot read the records from %u on", static_cast<unsigned>(cursor.nextRecord));
      return false;
    }
    cursor.nextRecord += static_cast<uint32_t>(cursor.recordsInBlock);
    return true;
  };
  for (uint32_t runIndex = 0; runIndex < runCount; runIndex++) {
    const uint64_t runStart = static_cast<uint64_t>(firstRun + runIndex) * recordsPerRun;
    cursors[runIndex].nextRecord = static_cast<uint32_t>(std::min<uint64_t>(runStart, totalRecords));
    cursors[runIndex].endRecord = static_cast<uint32_t>(std::min<uint64_t>(runStart + recordsPerRun, totalRecords));
    if (!readNextBlockOf(runIndex)) return false;
  }
  uint8_t* const gathered = run.get() + MERGE_FAN_IN * blockBytes;
  size_t gatheredRecords = 0;
  while (true) {
    int earliest = -1;
    const uint8_t* earliestRecord = nullptr;
    for (uint32_t runIndex = 0; runIndex < runCount; runIndex++) {
      const Cursor& cursor = cursors[runIndex];
      if (cursor.placeInBlock == cursor.recordsInBlock) continue;  // the run is used up
      const uint8_t* const record = run.get() + runIndex * blockBytes + cursor.placeInBlock * recordSize;
      if (earliest < 0 || isBefore(record, earliestRecord)) {
        earliest = static_cast<int>(runIndex);
        earliestRecord = record;
      }
    }
    if (earliest < 0) break;
    memcpy(gathered + gatheredRecords * recordSize, earliestRecord, recordSize);
    gatheredRecords++;
    Cursor& cursor = cursors[earliest];
    cursor.placeInBlock++;
    if (cursor.placeInBlock == cursor.recordsInBlock && !readNextBlockOf(static_cast<uint32_t>(earliest))) return false;
    if (gatheredRecords == RECORDS_PER_BLOCK) {
      if (output.write(gathered, blockBytes) != blockBytes) return false;
      gatheredRecords = 0;
    }
  }
  const size_t bytes = gatheredRecords * recordSize;
  return output.write(gathered, bytes) == bytes;
}
