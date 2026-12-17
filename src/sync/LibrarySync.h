#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// Keeps the books and sleep images on the SD card in step with a server that
// publishes them, and reports reading positions back to it.
//
// The server speaks plain text, one record per line, fields separated by
// single spaces with the free-text field last:
//   status/      v1 <shelf version> <changed at> <book count> <wallpapers version> <invoice carrier> <positions version>
//                <font supplements version>
//   latest/      L <changed at> <book id> <title>
//   books/       B <book id> <version> <file count> <title>     M <after>  when more follow
//   book/<id>/   F <size> <content version> <path>              P <spine> <page> <total> <offset or -> <path>
//   positions/   V <positions version>                          P ... as above, of positions other devices reported
//   wallpapers/  W <size> <content version> <file name>, then the lines of the wallpaper layout
//                (util/WallpaperLayout.h)
//   file/<path>, wallpaper/<file name>                          the bytes
//   progress/    POST, one "<spine> <page> <total> <offset or -> <path>" per line
//   reading_log/<log id>/                 O <bytes of this log the server already holds>
//   reading_log/<log id>/<start>/<end>/   POST, those bytes of the reading log (util/ReadingLog.h);
//                                         OK <stretches counted> <seconds> <stretches not counted>, or 409 with O <bytes>
//   reading_time/                         the reading time summary (util/ReadingStats.h)
//   wallpaper_layout/                     POST, the device's wallpaper layout; OK <wallpapers version> <changed at>
//   font_supplements/?families=<name>     Y <size> <content version> <family>/<file name>
//   font_supplement/<family>/<file name>  the bytes
// <offset> is the place of the page's first character within the spine item, counted in characters.
// Lists end with a line "E". Every request names the device in an X-Device header.
//
// Books: the device holds reading positions, the server holds the files. A
// file is fetched when it is missing or its content version differs from the
// one last fetched; the reading position of a replaced file is kept. Only
// files this code fetched are ever deleted.
namespace library_sync {

struct ServerStatus {
  std::string shelfVersion;
  std::string changedAt;
  std::string wallpapersVersion;
  // Empty when the server has none set.
  std::string invoiceCarrier;
  // Version of the reading positions other devices reported; "-" when there are none.
  std::string positionsVersion;
  // Version of the server's set of font supplement files; "-" when it has none.
  std::string fontSupplementsVersion;
  int bookCount = 0;
};

struct LatestBook {
  std::string changedAt;
  std::string title;
};

enum class Step : uint8_t {
  CheckingBooks,
  ReportingReadingTime,
  ReportingPositions,
  FetchingBooks,
  FetchingWallpapers,
  FetchingFontSupplements
};

struct Outcome {
  int booksFetched = 0;
  int booksDeleted = 0;
  int positionsReported = 0;
  int positionsRestored = 0;
  int wallpapersFetched = 0;
  int wallpapersDeleted = 0;
  // Stretches of the reading log the server took without counting them: their time lies days ahead
  // of the server's, which is a clock that was wrong when they were written.
  int readingStretchesNotCounted = 0;
  bool cancelled = false;
  // Empty when everything asked for was done.
  std::string error;
};

// Where the sync stands: `done` of `total` items of `step`, working on `name`. While a book is
// being worked on, `bookTitle` names it and it is number `bookNumber` of `bookCount`; otherwise
// the title is empty and the two numbers are 0. While a book's files are fetched, `done` and `total`
// count the files of that book that have to be fetched.
struct Progress {
  Step step = Step::CheckingBooks;
  int done = 0;
  int total = 0;
  const char* name = "";
  const char* bookTitle = "";
  int bookNumber = 0;
  int bookCount = 0;
};

// Called as work proceeds; returning false stops the sync at the next safe point.
using ProgressCallback = std::function<bool(const Progress& progress)>;

// One connection to the server, reused for every request of a visit.
class Session {
 public:
  explicit Session(std::string baseUrl);
  ~Session();
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;

  bool fetchStatusAndLatestBooks(ServerStatus& status, std::vector<LatestBook>& latest, std::string& error);

  // Brings the SD card up to `status` and saves what was reached, including a partial result when stopped early.
  Outcome syncAndSaveState(const ServerStatus& status, const ProgressCallback& onProgress);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// True when there is enough free memory for an encrypted connection.
bool hasMemoryForConnection();

// Where the server's order has a sleep image fetched from it, 0 for the first; -1 for an image that
// was not fetched from the server.
int fetchedWallpaperRankOf(const std::string& name);

// Drops a sleep image from the record of fetched ones, so that a sync does not bring it back as one
// that went missing. It is fetched again only when the server's set of images changes.
void forgetFetchedWallpaper(const std::string& name);

}  // namespace library_sync
