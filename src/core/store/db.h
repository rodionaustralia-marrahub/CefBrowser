#pragma once

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct sqlite3;

namespace rb::store {

struct HistoryRow {
  std::string url, title;
  int64_t visit_count, last_visit;
};

struct Suggestion {
  std::string url, title;
  int64_t visit_count, last_visit;
  bool bookmarked;
};

struct BookmarkRow {
  int64_t id, parent_id;
  std::string title, url;
  int position;
  int64_t created;
  bool is_folder;
};

enum class DownloadState { in_progress, paused, complete, cancelled, interrupted };
struct DownloadRow {
  uint32_t id = 0;
  std::string url, path, mime;
  int64_t total = 0, received = 0;
  DownloadState state = DownloadState::in_progress;
  int64_t started = 0, ended = 0;
  std::string error;
};

struct SessionHistoryEntry {
  std::string url, title;
};
struct SessionTab {
  std::string url, title, favicon_url;
  bool pinned = false, protected_ = false;
  int64_t last_active_ms = 0;
  double scroll_y = 0;
  std::vector<SessionHistoryEntry> history;
  int current_index = -1;
  bool is_private = false;
};
struct SessionWindow {
  std::vector<SessionTab> tabs;
  int active_tab_index = -1;
  std::string tab_layout = "horizontal";
};
struct SessionSnapshot {
  std::vector<SessionWindow> windows;
};

// Use one open instance per profile. Calls block and are internally serialized.
// All timestamps are Unix seconds, except last_active_ms. Strings are UTF-8.
// On failure, returns false or an empty result and populates optional err.
class ProfileDb {
 public:
  ProfileDb() = default;
  ~ProfileDb();
  ProfileDb(const ProfileDb&) = delete;
  ProfileDb& operator=(const ProfileDb&) = delete;

  bool Open(const std::filesystem::path& profile_dir, std::string* err = nullptr);
  void Close();

  bool AddVisit(std::string_view url, std::string_view title, int64_t ts, std::string* err = nullptr);
  bool UpdateTitle(std::string_view url, std::string_view title, std::string* err = nullptr);
  std::vector<HistoryRow> QueryHistory(std::string_view text, int limit, int offset = 0,
                                       std::string* err = nullptr);
  bool DeleteHistoryUrl(std::string_view url, std::string* err = nullptr);
  // Delete visits at or after since_ts and recompute aggregates from remaining visits.
  bool ClearHistory(int64_t since_ts, std::string* err = nullptr);
  std::vector<Suggestion> Suggest(std::string_view prefix_or_substring, int limit,
                                  std::string* err = nullptr);

  // Parent 0 is the implicit root. Adds append to the end of the parent.
  std::optional<int64_t> AddBookmark(int64_t parent_id, std::string_view title,
                                     std::string_view url, std::string* err = nullptr);
  std::optional<int64_t> AddFolder(int64_t parent_id, std::string_view title,
                                   std::string* err = nullptr);
  // Folder updates supply an empty URL.
  bool UpdateBookmark(int64_t id, std::string_view title, std::string_view url,
                      std::string* err = nullptr);
  // Positions are zero-based within the final list. Oversized positions append.
  bool MoveBookmark(int64_t id, int64_t new_parent, int position, std::string* err = nullptr);
  bool RemoveBookmark(int64_t id, std::string* err = nullptr);
  std::vector<BookmarkRow> ListChildren(int64_t parent_id, std::string* err = nullptr);
  bool IsBookmarked(std::string_view url, std::string* err = nullptr);
  std::string ExportBookmarksHtml(std::string* err = nullptr);
  // Appends the imported tree atomically, retaining file order and duplicates.
  bool ImportBookmarksHtml(std::string_view html, std::string* err = nullptr);

  bool UpsertDownload(const DownloadRow& row, std::string* err = nullptr);
  std::vector<DownloadRow> ListDownloads(std::string* err = nullptr);
  bool RemoveDownload(uint32_t id, std::string* err = nullptr);
  // Removes complete, cancelled and interrupted rows.
  bool ClearFinishedDownloads(std::string* err = nullptr);

  bool SaveSession(const SessionSnapshot& snapshot, std::string* err = nullptr);
  std::optional<SessionSnapshot> LoadSession(std::string* err = nullptr);

  bool SetKv(std::string_view key, std::string_view value, std::string* err = nullptr);
  std::optional<std::string> GetKv(std::string_view key, std::string* err = nullptr);

 private:
  template <typename Operation>
  auto Access(std::string* err, Operation operation) -> decltype(operation());
  std::optional<int64_t> AddBookmarkRow(int64_t parent_id, std::string_view title,
                                        std::optional<std::string_view> url, std::string* err);
  std::mutex mutex_;
  sqlite3* db_ = nullptr;
};

}  // namespace rb::store
