#pragma once

#include <cstdint>
#include <string>

// A log, on the card, of when pages were shown: the raw material for working out reading time
// elsewhere. Nothing is decided here about what counts as reading; only the moments are kept.
//
// The log is a text file. Its first line names the file:
//   I <id: 8 hex characters, random, made when the file is made>
// so that whoever is handed the log piece by piece can tell this file from the one before it. Every
// other line is one stretch of reading:
//   <Unix time of the first page shown> <seconds from each page to the next, comma separated> <book path>
// The book path has no leading slash and runs to the end of the line. A stretch is all in one book.
// A stretch is kept in memory while it grows and goes to the file when it is ended, when it has
// lasted APPEND_INTERVAL_MS, or when it holds MAX_GAPS gaps; a stretch cut short that way carries on
// as a new line that starts at the last page of the one before. A power cut loses at most the
// stretch in memory.
namespace reading_log {

constexpr char LOG_PATH[] = "/.crosspoint/reading_log.txt";

// A page of the book at `bookPath` was shown at `nowMs` (millis()). `nowEpoch` is the Unix time of
// that moment, or 0 when the clock is not to be trusted: a stretch is only begun with a time.
void notePageShown(const std::string& bookPath, uint32_t nowMs, int64_t nowEpoch);

// Ends the stretch in memory, if there is one, and appends it to the log.
void endStretchAndAppendToLog();

// Puts the id of the log on the card in `id`. A log whose first line is not an id line is first
// written anew with a new id line before everything it holds. False when there is no log or the
// card did not take the new file.
bool readLogIdOrRewriteLogWithNewId(std::string& id);

}  // namespace reading_log
