#include "store/db.h"

#include "common/util.h"
#include "json.hpp"
#include "sqlite3.h"
#include "store/bookmark_html.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>

namespace rb::store {
namespace {

using nlohmann::json;

void Report(std::string* err, const char* message) noexcept {
  if (err) {
    try {
      *err = message;
    } catch (...) {
    }
  }
}

void Check(sqlite3* db, int code) {
  if (code != SQLITE_OK) throw std::runtime_error(db ? sqlite3_errmsg(db) : sqlite3_errstr(code));
}

void Exec(sqlite3* db, const char* sql) {
  Check(db, sqlite3_exec(db, sql, nullptr, nullptr, nullptr));
}

class Statement {
 public:
  Statement(sqlite3* db, const char* sql) : db_(db) {
    Check(db, sqlite3_prepare_v2(db, sql, -1, &stmt_, nullptr));
  }
  ~Statement() { sqlite3_finalize(stmt_); }
  Statement(const Statement&) = delete;
  Statement& operator=(const Statement&) = delete;

  void Bind(int parameter, std::string_view text) {
    Check(db_, sqlite3_bind_text64(stmt_, parameter, text.empty() ? "" : text.data(),
                                  text.size(), SQLITE_TRANSIENT, SQLITE_UTF8));
  }
  void Bind(int parameter, int64_t number) {
    Check(db_, sqlite3_bind_int64(stmt_, parameter, number));
  }
  void Null(int parameter) { Check(db_, sqlite3_bind_null(stmt_, parameter)); }
  void Parent(int parameter, int64_t id) {
    if (id) Bind(parameter, id);
    else Null(parameter);
  }
  bool Row() {
    const auto code = sqlite3_step(stmt_);
    if (code == SQLITE_ROW) return true;
    if (code == SQLITE_DONE) return false;
    Check(db_, code);
    return false;
  }
  void Run() {
    if (Row()) throw std::runtime_error("Unexpected SQLite result row");
  }
  std::string Text(int column) const {
    const auto* data = sqlite3_column_text(stmt_, column);
    return data ? std::string(reinterpret_cast<const char*>(data),
                              sqlite3_column_bytes(stmt_, column)) : std::string{};
  }
  int64_t Integer(int column) const { return sqlite3_column_int64(stmt_, column); }
  bool IsNull(int column) const { return sqlite3_column_type(stmt_, column) == SQLITE_NULL; }

 private:
  sqlite3* db_;
  sqlite3_stmt* stmt_ = nullptr;
};

class Transaction {
 public:
  explicit Transaction(sqlite3* db) : db_(db) { Exec(db_, "BEGIN IMMEDIATE"); }
  ~Transaction() {
    if (db_) sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
  }
  Transaction(const Transaction&) = delete;
  Transaction& operator=(const Transaction&) = delete;
  void Commit() {
    Exec(db_, "COMMIT");
    db_ = nullptr;
  }

 private:
  sqlite3* db_;
};

void Migrate(sqlite3* db) {
  constexpr const char* migrations[] = {
      R"sql(
        CREATE TABLE history(
          id INTEGER PRIMARY KEY, url TEXT NOT NULL UNIQUE, title TEXT NOT NULL,
          visit_count INTEGER NOT NULL, last_visit INTEGER NOT NULL
        );
        CREATE INDEX history_recent ON history(last_visit DESC);
        CREATE TABLE visits(
          id INTEGER PRIMARY KEY, history_id INTEGER NOT NULL REFERENCES history(id) ON DELETE CASCADE,
          ts INTEGER NOT NULL
        );
        CREATE INDEX visits_by_history ON visits(history_id, ts);
        CREATE INDEX visits_by_time ON visits(ts);
        CREATE TABLE bookmarks(
          id INTEGER PRIMARY KEY AUTOINCREMENT,
          parent_id INTEGER REFERENCES bookmarks(id) DEFERRABLE INITIALLY DEFERRED,
          title TEXT NOT NULL, url TEXT, position INTEGER NOT NULL, created INTEGER NOT NULL
        );
        CREATE INDEX bookmarks_by_parent ON bookmarks(parent_id, position);
        CREATE INDEX bookmarks_by_url ON bookmarks(url);
      )sql",
      R"sql(
        CREATE TABLE downloads(
          id INTEGER PRIMARY KEY, url TEXT NOT NULL, path TEXT NOT NULL, mime TEXT NOT NULL,
          total INTEGER NOT NULL, received INTEGER NOT NULL, state TEXT NOT NULL
            CHECK(state IN ('in_progress', 'paused', 'complete', 'cancelled', 'interrupted')),
          started INTEGER NOT NULL, ended INTEGER NOT NULL, error TEXT NOT NULL
        );
        CREATE TABLE session(id INTEGER PRIMARY KEY CHECK(id=1), snapshot TEXT NOT NULL);
        CREATE TABLE kv(key TEXT PRIMARY KEY NOT NULL, value TEXT NOT NULL) WITHOUT ROWID;
      )sql"};
  Transaction transaction(db);
  Exec(db, "CREATE TABLE IF NOT EXISTS schema_version(id INTEGER PRIMARY KEY CHECK(id=1),"
           " version INTEGER NOT NULL); INSERT OR IGNORE INTO schema_version VALUES(1,0)");
  int64_t version = 0;
  {
    Statement query(db, "SELECT version FROM schema_version WHERE id=1");
    if (!query.Row()) throw std::runtime_error("Missing profile schema version");
    version = query.Integer(0);
  }
  if (version < 0 || version > static_cast<int64_t>(std::size(migrations))) {
    throw std::runtime_error("Unsupported profile schema version");
  }
  while (version < static_cast<int64_t>(std::size(migrations))) {
    Exec(db, migrations[version]);
    Statement update(db, "UPDATE schema_version SET version=? WHERE id=1");
    update.Bind(1, ++version);
    update.Run();
  }
  Statement recover(db, "UPDATE downloads SET state='interrupted', ended=?"
                        " WHERE state='in_progress'");
  recover.Bind(1, rb::NowSec());
  recover.Run();
  transaction.Commit();
}

std::string LikeText(std::string_view text) {
  std::string escaped;
  for (char character : text) {
    if (character == '%' || character == '_' || character == '\\') escaped += '\\';
    escaped += character;
  }
  return escaped;
}

BookmarkRow ReadBookmark(const Statement& row) {
  return {row.Integer(0), row.Integer(1), row.Text(2), row.Text(3),
          static_cast<int>(row.Integer(4)), row.Integer(5), row.IsNull(3)};
}

BookmarkRow FindBookmark(sqlite3* db, int64_t id) {
  Statement query(db, "SELECT id,parent_id,title,url,position,created FROM bookmarks WHERE id=?");
  query.Bind(1, id);
  if (!query.Row()) throw std::runtime_error("Bookmark does not exist");
  return ReadBookmark(query);
}

void CheckFolder(sqlite3* db, int64_t id) {
  if (id && !FindBookmark(db, id).is_folder) throw std::runtime_error("Parent is not a folder");
}

int64_t ChildCount(sqlite3* db, int64_t parent) {
  Statement query(db, "SELECT COUNT(*) FROM bookmarks WHERE parent_id IS ?");
  query.Parent(1, parent);
  query.Row();
  return query.Integer(0);
}

int64_t InsertBookmark(sqlite3* db, int64_t parent, std::string_view title,
                       std::optional<std::string_view> url, int64_t position, int64_t created) {
  Statement insert(db, "INSERT INTO bookmarks(parent_id,title,url,position,created) VALUES(?,?,?,?,?)");
  insert.Parent(1, parent);
  insert.Bind(2, title);
  if (url) insert.Bind(3, *url);
  else insert.Null(3);
  insert.Bind(4, position);
  insert.Bind(5, created);
  insert.Run();
  return sqlite3_last_insert_rowid(db);
}

void CloseGap(sqlite3* db, const BookmarkRow& bookmark) {
  Statement shift(db, "UPDATE bookmarks SET position=position-1 WHERE parent_id IS ? AND position>?");
  shift.Parent(1, bookmark.parent_id);
  shift.Bind(2, bookmark.position);
  shift.Run();
}

constexpr std::string_view kDownloadStates[]{"in_progress", "paused", "complete", "cancelled",
                                             "interrupted"};

}  // namespace

// The session is stored as one row so a reader sees a complete snapshot.
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(SessionHistoryEntry, url, title)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(SessionTab, url, title, favicon_url, pinned, protected_,
                                  last_active_ms, scroll_y, history, current_index)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(SessionWindow, tabs, active_tab_index, tab_layout)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(SessionSnapshot, windows)

template <typename Operation>
auto ProfileDb::Access(std::string* err, Operation operation) -> decltype(operation()) {
  try {
    std::lock_guard lock(mutex_);
    if (err) err->clear();
    if (!db_) throw std::runtime_error("Profile database is closed");
    return operation();
  } catch (const std::exception& exception) {
    Report(err, exception.what());
  } catch (...) {
    Report(err, "Profile database operation failed");
  }
  return {};
}

ProfileDb::~ProfileDb() {
  if (db_) sqlite3_close(db_);
}

bool ProfileDb::Open(const std::filesystem::path& profile_dir, std::string* err) try {
  std::lock_guard lock(mutex_);
  if (err) err->clear();
  if (db_) throw std::runtime_error("Close the current profile database before opening another");
  if (!profile_dir.empty()) std::filesystem::create_directories(profile_dir);
  const auto file = rb::WideToUtf8((profile_dir / "profile.sqlite").native());
  sqlite3* handle = nullptr;
  const auto code = sqlite3_open_v2(file.c_str(), &handle,
                                   SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
  std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(handle, sqlite3_close);
  Check(handle, code);
  Check(handle, sqlite3_busy_timeout(handle, 5000));
  Exec(handle, "PRAGMA foreign_keys=ON");
  {
    Statement wal(handle, "PRAGMA journal_mode=WAL");
    if (!wal.Row() || wal.Text(0) != "wal") throw std::runtime_error("Could not enable SQLite WAL");
  }
  // Durable commits also survive a system or power failure.
  Exec(handle, "PRAGMA synchronous=FULL");
  Migrate(handle);
  db_ = db.release();
  return true;
} catch (const std::exception& exception) {
  Report(err, exception.what());
  return false;
} catch (...) {
  Report(err, "Could not open the profile database");
  return false;
}

void ProfileDb::Close() try {
  std::lock_guard lock(mutex_);
  if (db_ && sqlite3_close(db_) == SQLITE_OK) db_ = nullptr;
} catch (...) {
}

bool ProfileDb::AddVisit(std::string_view url, std::string_view title, int64_t ts, std::string* err) {
  return Access(err, [&] {
    Transaction transaction(db_);
    Statement history(db_, R"sql(
      INSERT INTO history(url,title,visit_count,last_visit) VALUES(?,?,1,?)
      ON CONFLICT(url) DO UPDATE SET visit_count=visit_count+1, last_visit=MAX(last_visit,excluded.last_visit),
        title=CASE WHEN excluded.title<>'' AND (title='' OR excluded.last_visit>=last_visit)
                   THEN excluded.title ELSE title END
    )sql");
    history.Bind(1, url);
    history.Bind(2, title);
    history.Bind(3, ts);
    history.Run();
    Statement visit(db_, "INSERT INTO visits(history_id,ts) SELECT id,? FROM history WHERE url=?");
    visit.Bind(1, ts);
    visit.Bind(2, url);
    visit.Run();
    transaction.Commit();
    return true;
  });
}

bool ProfileDb::UpdateTitle(std::string_view url, std::string_view title, std::string* err) {
  return Access(err, [&] {
    Statement update(db_, "UPDATE history SET title=? WHERE url=?");
    update.Bind(1, title);
    update.Bind(2, url);
    update.Run();
    return true;
  });
}

std::vector<HistoryRow> ProfileDb::QueryHistory(std::string_view text, int limit, int offset,
                                               std::string* err) {
  return Access(err, [&] {
    const auto pattern = "%" + LikeText(text) + "%";
    Statement query(db_, R"sql(
      SELECT url,title,visit_count,last_visit FROM history
      WHERE url LIKE ?1 ESCAPE '\' OR title LIKE ?1 ESCAPE '\'
      ORDER BY last_visit DESC,id DESC LIMIT ?2 OFFSET ?3
    )sql");
    query.Bind(1, pattern);
    query.Bind(2, std::max(0, limit));
    query.Bind(3, std::max(0, offset));
    std::vector<HistoryRow> rows;
    while (query.Row()) rows.push_back({query.Text(0), query.Text(1), query.Integer(2), query.Integer(3)});
    return rows;
  });
}

bool ProfileDb::DeleteHistoryUrl(std::string_view url, std::string* err) {
  return Access(err, [&] {
    Statement remove(db_, "DELETE FROM history WHERE url=?");
    remove.Bind(1, url);
    remove.Run();
    return true;
  });
}

bool ProfileDb::ClearHistory(int64_t since_ts, std::string* err) {
  return Access(err, [&] {
    Transaction transaction(db_);
    Statement remove(db_, "DELETE FROM visits WHERE ts>=?");
    remove.Bind(1, since_ts);
    remove.Run();
    Statement prune(db_, "DELETE FROM history WHERE last_visit>=? AND"
                         " NOT EXISTS(SELECT 1 FROM visits WHERE history_id=history.id)");
    prune.Bind(1, since_ts);
    prune.Run();
    Statement update(db_, R"sql(
      UPDATE history SET (visit_count,last_visit)=
        (SELECT COUNT(*),MAX(ts) FROM visits WHERE history_id=history.id)
      WHERE last_visit>=?
    )sql");
    update.Bind(1, since_ts);
    update.Run();
    transaction.Commit();
    return true;
  });
}

std::vector<Suggestion> ProfileDb::Suggest(std::string_view text, int limit, std::string* err) {
  return Access(err, [&] {
    const auto prefix = LikeText(text) + "%";
    Statement query(db_, R"sql(
      WITH saved AS (
        SELECT url, title FROM bookmarks WHERE id IN (
          SELECT COALESCE(MIN(CASE WHEN title LIKE ?2 ESCAPE '\' THEN id END), MIN(id))
          FROM bookmarks WHERE url IS NOT NULL GROUP BY url
        )
      ), matches AS (
        SELECT h.url, CASE
          WHEN b.title LIKE ?2 ESCAPE '\' AND h.title NOT LIKE ?2 ESCAPE '\' THEN b.title
          WHEN h.title<>'' THEN h.title ELSE COALESCE(b.title,'') END AS title,
          h.visit_count,h.last_visit,b.url IS NOT NULL AS bookmarked
        FROM history h LEFT JOIN saved b ON b.url=h.url
        WHERE h.url LIKE ?2 ESCAPE '\' OR h.title LIKE ?2 ESCAPE '\' OR b.title LIKE ?2 ESCAPE '\'
        UNION ALL
        SELECT b.url,b.title,0,0,1 FROM saved b WHERE
          (b.url LIKE ?2 ESCAPE '\' OR b.title LIKE ?2 ESCAPE '\')
          AND NOT EXISTS(SELECT 1 FROM history h WHERE h.url=b.url)
      )
      SELECT url,title,visit_count,last_visit,bookmarked FROM matches
      ORDER BY (url LIKE ?1 ESCAPE '\') DESC,
        (visit_count * (1.0 + 4.0 / (1.0 + MAX(0.0, ?3 - CAST(last_visit AS REAL)) / 86400.0))
         + 12 * bookmarked) DESC, last_visit DESC, url
      LIMIT ?4
    )sql");
    query.Bind(1, prefix);
    query.Bind(2, "%" + prefix);
    query.Bind(3, rb::NowSec());
    query.Bind(4, std::max(0, limit));
    std::vector<Suggestion> rows;
    while (query.Row()) {
      rows.push_back({query.Text(0), query.Text(1), query.Integer(2), query.Integer(3),
                      query.Integer(4) != 0});
    }
    return rows;
  });
}

std::optional<int64_t> ProfileDb::AddBookmarkRow(int64_t parent_id, std::string_view title,
                                                 std::optional<std::string_view> url, std::string* err) {
  return Access(err, [&]() -> std::optional<int64_t> {
    Transaction transaction(db_);
    CheckFolder(db_, parent_id);
    const auto id = InsertBookmark(db_, parent_id, title, url, ChildCount(db_, parent_id), rb::NowSec());
    transaction.Commit();
    return id;
  });
}

std::optional<int64_t> ProfileDb::AddBookmark(int64_t parent_id, std::string_view title,
                                              std::string_view url, std::string* err) {
  return AddBookmarkRow(parent_id, title, url, err);
}

std::optional<int64_t> ProfileDb::AddFolder(int64_t parent_id, std::string_view title, std::string* err) {
  return AddBookmarkRow(parent_id, title, std::nullopt, err);
}

bool ProfileDb::UpdateBookmark(int64_t id, std::string_view title, std::string_view url,
                               std::string* err) {
  return Access(err, [&] {
    Transaction transaction(db_);
    const auto bookmark = FindBookmark(db_, id);
    if (bookmark.is_folder && !url.empty()) throw std::runtime_error("A folder cannot have a URL");
    Statement update(db_, "UPDATE bookmarks SET title=?,url=? WHERE id=?");
    update.Bind(1, title);
    if (bookmark.is_folder) update.Null(2);
    else update.Bind(2, url);
    update.Bind(3, id);
    update.Run();
    transaction.Commit();
    return true;
  });
}

bool ProfileDb::MoveBookmark(int64_t id, int64_t new_parent, int position, std::string* err) {
  return Access(err, [&] {
    if (position < 0) throw std::runtime_error("Bookmark position must be nonnegative");
    Transaction transaction(db_);
    const auto bookmark = FindBookmark(db_, id);
    CheckFolder(db_, new_parent);
    if (new_parent && bookmark.is_folder) {
      Statement ancestor(db_, R"sql(
        WITH RECURSIVE parents(id,parent_id) AS (
          SELECT id,parent_id FROM bookmarks WHERE id=?1
          UNION ALL SELECT b.id,b.parent_id FROM bookmarks b JOIN parents p ON b.id=p.parent_id
        )
        SELECT 1 FROM parents WHERE id=?2
      )sql");
      ancestor.Bind(1, new_parent);
      ancestor.Bind(2, id);
      if (ancestor.Row()) throw std::runtime_error("Cannot move a folder into itself or its descendants");
    }
    const bool same_parent = bookmark.parent_id == new_parent;
    const auto target = std::min<int64_t>(position, ChildCount(db_, new_parent) - same_parent);
    CloseGap(db_, bookmark);
    Statement shift(db_, "UPDATE bookmarks SET position=position+1"
                         " WHERE parent_id IS ? AND position>=? AND id<>?");
    shift.Parent(1, new_parent);
    shift.Bind(2, target);
    shift.Bind(3, id);
    shift.Run();
    Statement update(db_, "UPDATE bookmarks SET parent_id=?,position=? WHERE id=?");
    update.Parent(1, new_parent);
    update.Bind(2, target);
    update.Bind(3, id);
    update.Run();
    transaction.Commit();
    return true;
  });
}

bool ProfileDb::RemoveBookmark(int64_t id, std::string* err) {
  return Access(err, [&] {
    Transaction transaction(db_);
    const auto bookmark = FindBookmark(db_, id);
    Statement remove(db_, R"sql(
      WITH RECURSIVE subtree(id) AS (
        SELECT ? UNION ALL SELECT b.id FROM bookmarks b JOIN subtree s ON b.parent_id=s.id
      )
      DELETE FROM bookmarks WHERE id IN (SELECT id FROM subtree)
    )sql");
    remove.Bind(1, id);
    remove.Run();
    CloseGap(db_, bookmark);
    transaction.Commit();
    return true;
  });
}

std::vector<BookmarkRow> ProfileDb::ListChildren(int64_t parent_id, std::string* err) {
  return Access(err, [&] {
    Statement query(db_, "SELECT id,parent_id,title,url,position,created FROM bookmarks"
                         " WHERE parent_id IS ? ORDER BY position,id");
    query.Parent(1, parent_id);
    std::vector<BookmarkRow> rows;
    while (query.Row()) rows.push_back(ReadBookmark(query));
    return rows;
  });
}

bool ProfileDb::IsBookmarked(std::string_view url, std::string* err) {
  return Access(err, [&] {
    Statement query(db_, "SELECT 1 FROM bookmarks WHERE url=? LIMIT 1");
    query.Bind(1, url);
    return query.Row();
  });
}

std::string ProfileDb::ExportBookmarksHtml(std::string* err) {
  return Access(err, [&] {
    Statement query(db_, "SELECT id,parent_id,title,url,position,created FROM bookmarks"
                         " ORDER BY parent_id,position,id");
    std::vector<BookmarkRow> rows;
    while (query.Row()) rows.push_back(ReadBookmark(query));
    return detail::EncodeBookmarks(rows);
  });
}

bool ProfileDb::ImportBookmarksHtml(std::string_view html, std::string* err) {
  return Access(err, [&] {
    const auto entries = detail::DecodeBookmarks(html);
    Transaction transaction(db_);
    std::vector<int64_t> ids;
    ids.reserve(entries.size());
    std::vector<int64_t> positions(entries.size() + 1);
    positions.front() = ChildCount(db_, 0);
    const auto now = rb::NowSec();
    for (const auto& entry : entries) {
      const auto parent = entry.parent ? ids[*entry.parent] : 0;
      auto& position = positions[entry.parent ? *entry.parent + 1 : 0];
      const auto url = entry.url ? std::optional<std::string_view>(*entry.url) : std::nullopt;
      ids.push_back(InsertBookmark(db_, parent, entry.title, url, position++, entry.created.value_or(now)));
    }
    transaction.Commit();
    return true;
  });
}

bool ProfileDb::UpsertDownload(const DownloadRow& row, std::string* err) {
  return Access(err, [&] {
    const auto state = static_cast<size_t>(row.state);
    if (state >= std::size(kDownloadStates)) throw std::runtime_error("Invalid download state");
    Statement query(db_, R"sql(
      INSERT INTO downloads(id,url,path,mime,total,received,state,started,ended,error)
      VALUES(?,?,?,?,?,?,?,?,?,?) ON CONFLICT(id) DO UPDATE SET
        url=excluded.url,path=excluded.path,mime=excluded.mime,total=excluded.total,
        received=excluded.received,state=excluded.state,started=excluded.started,
        ended=excluded.ended,error=excluded.error
    )sql");
    query.Bind(1, row.id);
    query.Bind(2, row.url);
    query.Bind(3, row.path);
    query.Bind(4, row.mime);
    query.Bind(5, row.total);
    query.Bind(6, row.received);
    query.Bind(7, kDownloadStates[state]);
    query.Bind(8, row.started);
    query.Bind(9, row.ended);
    query.Bind(10, row.error);
    query.Run();
    return true;
  });
}

std::vector<DownloadRow> ProfileDb::ListDownloads(std::string* err) {
  return Access(err, [&] {
    Statement query(db_, "SELECT id,url,path,mime,total,received,state,started,ended,error"
                         " FROM downloads ORDER BY started DESC,id DESC");
    std::vector<DownloadRow> rows;
    while (query.Row()) {
      const auto state = query.Text(6);
      const auto it = std::find(std::begin(kDownloadStates), std::end(kDownloadStates), state);
      if (it == std::end(kDownloadStates)) throw std::runtime_error("Invalid stored download state");
      rows.push_back({static_cast<uint32_t>(query.Integer(0)), query.Text(1), query.Text(2),
                      query.Text(3), query.Integer(4), query.Integer(5),
                      static_cast<DownloadState>(it - std::begin(kDownloadStates)), query.Integer(7),
                      query.Integer(8), query.Text(9)});
    }
    return rows;
  });
}

bool ProfileDb::RemoveDownload(uint32_t id, std::string* err) {
  return Access(err, [&] {
    Statement query(db_, "DELETE FROM downloads WHERE id=?");
    query.Bind(1, id);
    query.Run();
    return true;
  });
}

bool ProfileDb::ClearFinishedDownloads(std::string* err) {
  return Access(err, [&] {
    Exec(db_, "DELETE FROM downloads WHERE state IN ('complete','cancelled','interrupted')");
    return true;
  });
}

bool ProfileDb::SaveSession(const SessionSnapshot& snapshot, std::string* err) {
  return Access(err, [&] {
    for (const auto& window : snapshot.windows) {
      for (const auto& tab : window.tabs) {
        if (tab.is_private) throw std::runtime_error("Cannot save a session containing a private tab");
        if (!std::isfinite(tab.scroll_y)) throw std::runtime_error("Invalid tab scroll position");
      }
    }
    const auto serialized = json(snapshot).dump();
    Transaction transaction(db_);
    Statement save(db_, "INSERT INTO session VALUES(1,?) ON CONFLICT(id) DO UPDATE SET snapshot=excluded.snapshot");
    save.Bind(1, serialized);
    save.Run();
    transaction.Commit();
    return true;
  });
}

std::optional<SessionSnapshot> ProfileDb::LoadSession(std::string* err) {
  return Access(err, [&]() -> std::optional<SessionSnapshot> {
    Statement query(db_, "SELECT snapshot FROM session WHERE id=1");
    if (!query.Row()) return std::nullopt;
    return json::parse(query.Text(0)).get<SessionSnapshot>();
  });
}

bool ProfileDb::SetKv(std::string_view key, std::string_view value, std::string* err) {
  return Access(err, [&] {
    Statement query(db_, "INSERT INTO kv VALUES(?,?) ON CONFLICT(key) DO UPDATE SET value=excluded.value");
    query.Bind(1, key);
    query.Bind(2, value);
    query.Run();
    return true;
  });
}

std::optional<std::string> ProfileDb::GetKv(std::string_view key, std::string* err) {
  return Access(err, [&]() -> std::optional<std::string> {
    Statement query(db_, "SELECT value FROM kv WHERE key=?");
    query.Bind(1, key);
    if (!query.Row()) return std::nullopt;
    return query.Text(0);
  });
}

}  // namespace rb::store
