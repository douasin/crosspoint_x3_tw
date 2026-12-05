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
      // One record more than a run: the last slot is the record held aside while sorting.
      run(makeUniqueNoThrow<uint8_t[]>((RECORDS_PER_RUN + 1) * recordSize)) {}

FixedRecordCardSorter::~FixedRecordCardSorter() {
  if (!runFile.isOpen()) return;
  runFile.close();
  Storage.remove(runFilePath.c_str());
}

bool FixedRecordCardSorter::addRecordAndWriteRunWhenFull(const void* record) {
  memcpy(run.get() + recordsInRun * recordSize, record, recordSize);
  recordsInRun++;
  totalRecords++;
  if (recordsInRun < RECORDS_PER_RUN) return true;
  return sortRunInMemoryAndAppendItToRunFile();
}

// An insertion sort that moves whole records: at most RECORDS_PER_RUN of them, and no memory
// beyond the one record held aside.
void FixedRecordCardSorter::sortRunInMemory() {
  uint8_t* const records = run.get();
  uint8_t* const held = records + RECORDS_PER_RUN * recordSize;
  for (size_t i = 1; i < recordsInRun; i++) {
    memcpy(held, records + i * recordSize, recordSize);
    size_t place = i;
    while (place > 0 && isBefore(held, records + (place - 1) * recordSize)) {
      memcpy(records + place * recordSize, records + (place - 1) * recordSize, recordSize);
      place--;
    }
    memcpy(records + place * recordSize, held, recordSize);
  }
}

bool FixedRecordCardSorter::sortRunInMemoryAndAppendItToRunFile() {
  sortRunInMemory();
  if (runsWritten >= MAX_RUNS) {
    LOG_ERR("SORT", "More records than %u runs hold", static_cast<unsigned>(MAX_RUNS));
    return false;
  }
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
  if (merged) {
    merged = Storage.openFileForRead("SORT", runFilePath, runFile) && mergeRunsInto(output);
    if (runFile.isOpen()) runFile.close();
  }
  Storage.remove(runFilePath.c_str());
  return merged;
}

// Each run is read one record at a time through its own cursor; the earliest record among the
// cursors is written next. The run buffer, no longer needed for collecting, gathers the output.
bool FixedRecordCardSorter::mergeRunsInto(HalFile& output) {
  struct Cursor {
    uint32_t nextRecord;  // index in the run file of the record after the one held
    uint32_t endRecord;
    bool holdsRecord;
  };
  Cursor cursors[MAX_RUNS];
  auto held = makeUniqueNoThrow<uint8_t[]>(runsWritten * recordSize);
  if (!held) {
    LOG_ERR("SORT", "No memory to merge %u runs", static_cast<unsigned>(runsWritten));
    return false;
  }
  const auto readNextRecordOf = [&](const uint32_t runIndex) {
    Cursor& cursor = cursors[runIndex];
    cursor.holdsRecord = false;
    if (cursor.nextRecord >= cursor.endRecord) return true;
    if (!runFile.seekSet(static_cast<size_t>(cursor.nextRecord) * recordSize) ||
        runFile.read(held.get() + runIndex * recordSize, recordSize) != static_cast<int>(recordSize)) {
      LOG_ERR("SORT", "Cannot read record %u of %s", static_cast<unsigned>(cursor.nextRecord), runFilePath.c_str());
      return false;
    }
    cursor.nextRecord++;
    cursor.holdsRecord = true;
    return true;
  };
  for (uint32_t runIndex = 0; runIndex < runsWritten; runIndex++) {
    cursors[runIndex].nextRecord = runIndex * RECORDS_PER_RUN;
    cursors[runIndex].endRecord = std::min<uint32_t>((runIndex + 1) * RECORDS_PER_RUN, totalRecords);
    if (!readNextRecordOf(runIndex)) return false;
  }
  uint8_t* const gathered = run.get();
  size_t gatheredRecords = 0;
  for (uint32_t written = 0; written < totalRecords; written++) {
    int earliest = -1;
    for (uint32_t runIndex = 0; runIndex < runsWritten; runIndex++) {
      if (!cursors[runIndex].holdsRecord) continue;
      if (earliest < 0 || isBefore(held.get() + runIndex * recordSize, held.get() + earliest * recordSize)) {
        earliest = static_cast<int>(runIndex);
      }
    }
    // Every record is in exactly one run, so some cursor holds one until all are written.
    memcpy(gathered + gatheredRecords * recordSize, held.get() + earliest * recordSize, recordSize);
    gatheredRecords++;
    if (!readNextRecordOf(static_cast<uint32_t>(earliest))) return false;
    if (gatheredRecords == RECORDS_PER_RUN || written + 1 == totalRecords) {
      const size_t bytes = gatheredRecords * recordSize;
      if (output.write(gathered, bytes) != bytes) return false;
      gatheredRecords = 0;
    }
  }
  return true;
}
