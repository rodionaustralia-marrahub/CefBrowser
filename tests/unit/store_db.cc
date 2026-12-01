#include "test.h"

#include "common/util.h"
#include "sqlite3.h"
#include "store/db.h"

#include <atomic>
#include <limits>
#include <memory>
#include <thread>

using namespace rb::store;

namespace {

void CheckOpen(ProfileDb& db, const std::filesystem::path& dir) {
  std::string err;
  if (!db.Open(dir, &err)) throw std::runtime_error(err);
  CHECK(err.empty());
}

void ExecuteFixture(const std::filesystem::path& dir, const char* sql) {
  const auto path = rb::WideToUtf8((dir / "profile.sqlite").native());
  sqlite3* handle = nullptr;
  const int status = sqlite3_open(path.c_str(), &handle);
  std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(handle, sqlite3_close);
  if (status != SQLITE_OK || sqlite3_exec(db.get(), sql, nullptr, nullptr, nullptr) != SQLITE_OK) {
    throw std::runtime_error(db ? sqlite3_errmsg(db.get()) : sqlite3_errstr(status));
  }
}

}  // namespace

TEST(store_db_empty_migration_reopen_and_kv) {
  const auto dir = rbtest::TempDir("store_db_empty");
  CHECK(rb::WriteFileAtomic(dir / "profile.sqlite", ""));
  ProfileDb db;
  std::string err;
  CHECK(!db.SetKv("closed", "value", &err));
  CHECK(!err.empty());
  CheckOpen(db, dir);
  CHECK(!db.GetKv("missing", &err));
  CHECK(err.empty());
  CHECK(db.SetKv("module.key", "one"));
  CHECK(db.SetKv("module.key", "two"));
  CHECK(db.SetKv("empty", ""));
  CHECK(db.SetKv("bytes", std::string("a\0b", 3)));
  CHECK(db.AddVisit("https://example.invalid", "History", 4));
  CHECK(db.AddBookmark(0, "Bookmark", "https://example.invalid").has_value());
  CHECK(std::filesystem::exists(dir / "profile.sqlite-wal"));
  db.Close();
  CheckOpen(db, dir);
  CHECK_EQ(db.GetKv("module.key").value(), "two");
  CHECK_EQ(db.GetKv("empty").value(), "");
  CHECK_EQ(db.GetKv("bytes").value().size(), 3u);
  CHECK_EQ(db.QueryHistory("", 10).at(0).title, "History");
  CHECK_EQ(db.ListChildren(0).at(0).title, "Bookmark");
}

TEST(store_db_migrates_previous_schema_and_rejects_future_schema) {
  const auto dir = rbtest::TempDir("store_db_migrations");
  ProfileDb db;
  CheckOpen(db, dir);
  CHECK(db.AddVisit("https://example.invalid/v1", "Before migration", 1));
  db.Close();
  ExecuteFixture(dir, "DROP TABLE kv; DROP TABLE session; DROP TABLE downloads;"
                      " UPDATE schema_version SET version=1");
  CheckOpen(db, dir);
  CHECK_EQ(db.QueryHistory("", 10).at(0).title, "Before migration");
  CHECK(db.SetKv("migration", "v2"));
  CHECK(db.ListDownloads().empty());
  CHECK(!db.LoadSession());
  db.Close();
  ExecuteFixture(dir, "UPDATE schema_version SET version=999");
  std::string err;
  CHECK(!db.Open(dir, &err));
  CHECK(err.find("schema version") != std::string::npos);
  ExecuteFixture(dir, "UPDATE schema_version SET version=2");
  CheckOpen(db, dir);
  CHECK_EQ(db.GetKv("migration").value(), "v2");
}

TEST(store_db_history_counts_search_pagination_and_deletion) {
  ProfileDb db;
  CheckOpen(db, rbtest::TempDir("store_db_history"));
  const std::string url = "https://example.invalid/a%_\\'";
  CHECK(db.AddVisit(url, "Original", 10));
  CHECK(db.AddVisit(url, "Newer", 40));
  CHECK(db.AddVisit(url, "Older", 20));
  CHECK(db.AddVisit("https://example.invalid/abc", "Other at 50", 50));
  auto rows = db.QueryHistory("", 1, 1);
  CHECK_EQ(rows.size(), 1u);
  CHECK_EQ(rows.at(0).url, url);
  CHECK_EQ(rows.at(0).visit_count, 3);
  CHECK_EQ(rows.at(0).last_visit, 40);
  CHECK_EQ(rows.at(0).title, "Newer");
  CHECK(db.UpdateTitle(url, "Updated %_\\' title"));
  for (auto search : {"%", "_", "\\", "%_\\'", "Updated"}) {
    rows = db.QueryHistory(search, 10);
    CHECK_EQ(rows.size(), 1u);
    CHECK_EQ(rows.at(0).title, "Updated %_\\' title");
  }
  CHECK(db.QueryHistory("' OR 1=1 --", 10).empty());
  CHECK(db.QueryHistory("", 0).empty());
  CHECK(db.ClearHistory(40));
  rows = db.QueryHistory("", 10);
  CHECK_EQ(rows.size(), 1u);
  CHECK_EQ(rows.at(0).visit_count, 2);
  CHECK_EQ(rows.at(0).last_visit, 20);
  CHECK(db.DeleteHistoryUrl(url));
  CHECK(db.QueryHistory("", 10).empty());
  CHECK(db.AddVisit(url, "Again", 60));
  CHECK_EQ(db.QueryHistory("", 10).at(0).visit_count, 1);
  CHECK(db.ClearHistory(0));
  CHECK(db.QueryHistory("", 10).empty());
}

TEST(store_db_suggestions_prefix_frecency_and_bookmarks) {
  ProfileDb db;
  CheckOpen(db, rbtest::TempDir("store_db_suggestions"));
  const auto now = rb::NowSec();
  const auto prefix = "https://example.invalid/%_\\search";
  CHECK(db.AddVisit(prefix, "Literal path", now - 100 * 86400));
  for (int i = 0; i < 8; ++i) {
    CHECK(db.AddVisit("https://example.invalid/frequent", "https://example.invalid/%_\\ Frequent", now));
  }
  auto matches = db.Suggest("https://example.invalid/%_\\", 10);
  CHECK_EQ(matches.size(), 2u);
  CHECK_EQ(matches.at(0).url, prefix);
  CHECK_EQ(matches.at(1).visit_count, 8);
  CHECK(db.Suggest("https://example.invalid/_\\", 10).empty());

  CHECK(db.AddVisit("https://example.invalid/a", "needle", now - 100 * 86400));
  CHECK(db.AddVisit("https://example.invalid/b", "needle", now));
  CHECK(db.AddVisit("https://example.invalid/c", "needle", now));
  CHECK(db.AddVisit("https://example.invalid/c", "needle", now));
  CHECK(db.AddBookmark(0, "different name", "https://example.invalid/a").has_value());
  CHECK(db.AddBookmark(0, "needle", "https://example.invalid/a").has_value());
  CHECK(db.AddBookmark(0, "Saved only needle", "https://example.invalid/saved").has_value());
  matches = db.Suggest("needle", 10);
  CHECK_EQ(matches.size(), 4u);
  CHECK_EQ(matches.at(0).url, "https://example.invalid/a");
  CHECK(matches.at(0).bookmarked);
  CHECK_EQ(matches.at(1).url, "https://example.invalid/saved");
  CHECK_EQ(matches.at(1).visit_count, 0);
  CHECK_EQ(matches.at(2).url, "https://example.invalid/c");
  CHECK_EQ(matches.at(3).url, "https://example.invalid/b");
  CHECK_EQ(db.Suggest("needle", 2).size(), 2u);
  matches = db.Suggest("different name", 10);
  CHECK_EQ(matches.size(), 1u);
  CHECK_EQ(matches.at(0).title, "different name");
  CHECK(db.RemoveBookmark(db.ListChildren(0).at(0).id));
  CHECK(db.RemoveBookmark(db.ListChildren(0).at(0).id));
  matches = db.Suggest("needle", 10);
  CHECK_EQ(matches.at(3).url, "https://example.invalid/a");
}

TEST(store_db_bookmark_tree_moves_reorder_delete_and_errors) {
  ProfileDb db;
  CheckOpen(db, rbtest::TempDir("store_db_bookmark_tree"));
  const auto folder = db.AddFolder(0, "Folder").value();
  const auto nested = db.AddFolder(folder, "Nested").value();
  const auto item_a = db.AddBookmark(0, "A", "https://example.invalid/a").value();
  const auto item_b = db.AddBookmark(0, "B", "https://example.invalid/b").value();
  CHECK(db.MoveBookmark(item_b, 0, 0));
  auto roots = db.ListChildren(0);
  CHECK_EQ(roots.at(0).id, item_b);
  CHECK_EQ(roots.at(1).id, folder);
  CHECK_EQ(roots.at(2).id, item_a);
  CHECK_EQ(roots.at(2).position, 2);
  CHECK(db.MoveBookmark(item_b, 0, 99));
  CHECK_EQ(db.ListChildren(0).at(2).id, item_b);
  CHECK(!db.MoveBookmark(folder, folder, 0));
  CHECK(!db.MoveBookmark(folder, nested, 0));
  CHECK(!db.MoveBookmark(item_a, item_b, 0));
  CHECK(!db.MoveBookmark(item_a, 0, -1));
  CHECK(!db.AddFolder(item_a, "Invalid parent"));
  CHECK(!db.UpdateBookmark(folder, "Invalid", "https://example.invalid"));
  CHECK(db.UpdateBookmark(folder, "Renamed", ""));
  CHECK(db.UpdateBookmark(item_a, "Renamed A", "https://example.invalid/new"));
  CHECK(!db.IsBookmarked("https://example.invalid/a"));
  CHECK(db.IsBookmarked("https://example.invalid/new"));
  CHECK(db.MoveBookmark(item_a, folder, 0));
  auto children = db.ListChildren(folder);
  CHECK_EQ(children.at(0).parent_id, folder);
  CHECK_EQ(children.at(0).id, item_a);
  CHECK_EQ(children.at(1).position, 1);
  CHECK(db.MoveBookmark(item_a, nested, 0));
  CHECK_EQ(db.ListChildren(folder).at(0).position, 0);
  CHECK(db.RemoveBookmark(folder));
  CHECK(!db.IsBookmarked("https://example.invalid/new"));
  CHECK(db.ListChildren(nested).empty());
  roots = db.ListChildren(0);
  CHECK_EQ(roots.size(), 1u);
  CHECK_EQ(roots.at(0).id, item_b);
  CHECK_EQ(roots.at(0).position, 0);
}

TEST(store_db_bookmark_html_import_export_round_trip) {
  ProfileDb source;
  CheckOpen(source, rbtest::TempDir("store_db_html_source"));
  const auto input = R"html(<!DOCTYPE NETSCAPE-Bookmark-file-1>
    <!-- exported bookmark file -->
    <dl><p>
    <dt><h3 ADD_DATE='29'>F&#246;lder &amp; &#x1F680;</h3>
      <Dl><p>
        <DT><H3 ADD_DATE=31>Empty</H3><DL><p></DL><p>
        <DT><A HREF='https://example.invalid/?x=1&amp;y=&quot;&gt;' ADD_DATE="42">" &lt;例&gt; &#39;</A>
        <DD>Optional description
      </Dl><p>
    <DT><A href=https://example.invalid/plain>Plain</A>
    </dl><p>)html";
  CHECK(source.ImportBookmarksHtml(input));
  const auto roots = source.ListChildren(0);
  CHECK_EQ(roots.size(), 2u);
  CHECK(roots.at(0).is_folder);
  CHECK_EQ(roots.at(0).title, "Földer & 🚀");
  CHECK_EQ(roots.at(0).created, 29);
  const auto children = source.ListChildren(roots.at(0).id);
  CHECK_EQ(children.size(), 2u);
  CHECK(children.at(0).is_folder);
  CHECK_EQ(children.at(1).url, "https://example.invalid/?x=1&y=\">");
  CHECK_EQ(children.at(1).title, "\" <例> '");
  CHECK_EQ(children.at(1).created, 42);
  const auto html = source.ExportBookmarksHtml();
  CHECK(html.starts_with("<!DOCTYPE NETSCAPE-Bookmark-file-1>"));
  CHECK(html.find("&quot;&gt;") != std::string::npos);

  ProfileDb target;
  CheckOpen(target, rbtest::TempDir("store_db_html_target"));
  CHECK(target.ImportBookmarksHtml(html));
  CHECK_EQ(target.ExportBookmarksHtml(), html);
  CHECK(!target.ImportBookmarksHtml("<DL><DT><A HREF='valid'>Valid</A><DL><DT><A>Missing</A>"));
  CHECK_EQ(target.ExportBookmarksHtml(), html);
  CHECK(target.ImportBookmarksHtml(html));
  CHECK_EQ(target.ListChildren(0).size(), 4u);
}

TEST(store_db_downloads_upsert_recovery_and_removal) {
  const auto dir = rbtest::TempDir("store_db_downloads");
  ProfileDb db;
  CheckOpen(db, dir);
  DownloadRow row{std::numeric_limits<uint32_t>::max(), "https://example.invalid/download", "資料.zip",
                  "application/zip", 100, 30, DownloadState::in_progress, 12, 0, ""};
  CHECK(db.UpsertDownload(row));
  row.received = 45;
  CHECK(db.UpsertDownload(row));
  using enum DownloadState;
  CHECK(db.UpsertDownload({1, "a", "a", "a", 10, 5, paused, 8, 0, ""}));
  CHECK(db.UpsertDownload({2, "b", "b", "b", 10, 10, complete, 9, 15, ""}));
  CHECK(db.UpsertDownload({3, "c", "c", "c", 10, 3, cancelled, 10, 13, "test"}));
  db.Close();
  CheckOpen(db, dir);
  const auto downloads = db.ListDownloads();
  CHECK_EQ(downloads.size(), 4u);
  const auto& recovered = downloads.at(0);
  CHECK_EQ(recovered.id, row.id);
  CHECK_EQ(recovered.url, row.url);
  CHECK_EQ(recovered.path, row.path);
  CHECK_EQ(recovered.mime, row.mime);
  CHECK_EQ(recovered.total, row.total);
  CHECK_EQ(recovered.received, 45);
  CHECK(recovered.state == interrupted);
  CHECK_EQ(recovered.started, 12);
  CHECK(recovered.ended >= recovered.started);
  CHECK(downloads.at(1).state == cancelled);
  CHECK_EQ(downloads.at(1).error, "test");
  CHECK_EQ(downloads.at(2).ended, 15);
  CHECK(db.ClearFinishedDownloads());
  CHECK_EQ(db.ListDownloads().size(), 1u);
  CHECK(db.ListDownloads().at(0).state == paused);
  CHECK(db.RemoveDownload(1));
  CHECK(db.ListDownloads().empty());
}

TEST(store_db_session_round_trip_private_refusal_and_atomic_replace) {
  const auto dir = rbtest::TempDir("store_db_session");
  ProfileDb db;
  CheckOpen(db, dir);
  CHECK(!db.LoadSession());
  SessionTab tab;
  tab.url = "https://example.invalid/initial";
  tab.title = "日本語 — Привет 🌏";
  tab.favicon_url = "https://example.invalid/favicon.ico";
  tab.pinned = true;
  tab.protected_ = true;
  tab.last_active_ms = 1712345678901;
  tab.scroll_y = 173.25;
  tab.history = {{"https://example.invalid/first", "Başlık"}, {tab.url, tab.title}};
  tab.current_index = 1;
  SessionSnapshot snapshot{{{{tab, {}}, 1, "vertical"}, {{tab}, 0, "horizontal"}}};
  CHECK(db.SaveSession(snapshot));
  auto rejected = snapshot;
  rejected.windows.at(1).tabs.at(0).is_private = true;
  rejected.windows.at(0).tabs.at(0).title = "should not be persisted";
  std::string err;
  CHECK(!db.SaveSession(rejected, &err));
  CHECK(err.find("private tab") != std::string::npos);
  db.Close();
  // Close an independent connection with a write still pending, then reopen.
  ExecuteFixture(dir, "BEGIN IMMEDIATE; UPDATE session SET snapshot='uncommitted'");
  CheckOpen(db, dir);
  const auto loaded = db.LoadSession().value();
  CHECK_EQ(loaded.windows.size(), 2u);
  CHECK_EQ(loaded.windows.at(0).tabs.size(), 2u);
  CHECK_EQ(loaded.windows.at(0).active_tab_index, 1);
  CHECK_EQ(loaded.windows.at(0).tab_layout, "vertical");
  CHECK_EQ(loaded.windows.at(1).active_tab_index, 0);
  CHECK_EQ(loaded.windows.at(1).tab_layout, "horizontal");
  const auto& restored = loaded.windows.at(0).tabs.at(0);
  CHECK_EQ(restored.title, tab.title);
  CHECK_EQ(restored.url, tab.url);
  CHECK_EQ(restored.favicon_url, tab.favicon_url);
  CHECK(restored.pinned && restored.protected_ && !restored.is_private);
  CHECK_EQ(restored.last_active_ms, tab.last_active_ms);
  CHECK_EQ(restored.scroll_y, tab.scroll_y);
  CHECK_EQ(restored.current_index, 1);
  CHECK_EQ(restored.history.at(0).title, "Başlık");
  CHECK_EQ(restored.history.at(1).url, tab.url);
  CHECK(db.SaveSession({}));
  CHECK(db.LoadSession().value().windows.empty());
}

TEST(store_db_concurrent_visits_are_serialized) {
  ProfileDb db;
  CheckOpen(db, rbtest::TempDir("store_db_concurrent"));
  std::atomic<int> errors = 0;
  std::vector<std::jthread> workers;
  for (int worker = 0; worker < 4; ++worker) {
    workers.emplace_back([&db, &errors, worker] {
      for (int visit = 1; visit <= 30; ++visit) {
        if (!db.AddVisit("https://example.invalid/concurrent", "Concurrent", worker * 30 + visit)) {
          ++errors;
        }
      }
    });
  }
  workers.clear();
  CHECK_EQ(errors.load(), 0);
  const auto rows = db.QueryHistory("", 10);
  CHECK_EQ(rows.size(), 1u);
  CHECK_EQ(rows.at(0).visit_count, 120);
  CHECK_EQ(rows.at(0).last_visit, 120);
}
