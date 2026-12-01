#include "test.h"
#include "cache/cache_store.h"
#include "common/util.h"
#include "sqlite3.h"

#include <windows.h>

#include <atomic>
#include <fstream>
#include <stdexcept>
#include <thread>

using namespace rb::cache;
namespace fs = std::filesystem;

namespace {

WriteRequest Request(std::string url, std::string mime = "application/octet-stream",
                     int64_t start = 0, int64_t total = -1) {
  WriteRequest request;
  request.url = std::move(url);
  request.mime = std::move(mime);
  request.range_start = start;
  request.total_size = total;
  request.policy = {true, true, rb::NowSec() + 3600, {}, {}, "fresh"};
  return request;
}
std::unique_ptr<CacheStore> Open(const fs::path& dir, Limits limits = {}) {
  std::string error;
  auto store = CacheStore::Open(dir, limits, &error);
  if (!store) throw std::runtime_error("Open: " + error);
  return store;
}
Entry Get(CacheStore& store, const std::string& url) {
  const auto entry = store.Find(url);
  if (!entry) throw std::runtime_error("Missing entry: " + url);
  return *entry;
}
Entry Put(CacheStore& store, const WriteRequest& request, std::string_view data) {
  auto writer = store.BeginWrite(request);
  if (!writer || !writer->Append(data.data(), data.size()) || !writer->Commit())
    throw std::runtime_error("Write failed: " + request.url);
  return Get(store, request.url);
}
fs::path Blob(const fs::path& dir, const Entry& entry) {
  return dir / "blobs" / entry.sha256.substr(0, 2) / entry.sha256;
}
size_t Files(const fs::path& dir) {
  size_t count = 0;
  for (const auto& file : fs::recursive_directory_iterator(dir))
    if (file.is_regular_file()) ++count;
  return count;
}
std::string Read(const std::shared_ptr<CacheStore::Reader>& reader) {
  if (!reader) throw std::runtime_error("Could not open reader");
  std::string result;
  char buffer[32]{};
  while (true) {
    const auto n = reader->Read(buffer, sizeof(buffer));
    if (n < 0) throw std::runtime_error("Read failed");
    if (n == 0) break;
    result.append(buffer, n);
  }
  CHECK_EQ(reader->remaining(), 0);
  return result;
}
std::string Contents(const fs::path& path) {
  const auto data = rb::ReadFile(path);
  if (!data) throw std::runtime_error("Cannot read " + path.string());
  return *data;
}
void File(const fs::path& path, std::string_view data) {
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (!file.write(data.data(), static_cast<std::streamsize>(data.size())))
    throw std::runtime_error("Cannot write test file");
}
struct Handle {
  explicit Handle(const fs::path& path, DWORD share = FILE_SHARE_READ | FILE_SHARE_DELETE)
      : value(CreateFileW(path.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING,
                          FILE_ATTRIBUTE_NORMAL, nullptr)) {
    if (value == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot open test file");
  }
  ~Handle() { CloseHandle(value); }
  HANDLE value;
};
BY_HANDLE_FILE_INFORMATION Identity(const fs::path& path) {
  const Handle handle(path);
  BY_HANDLE_FILE_INFORMATION info{};
  if (!GetFileInformationByHandle(handle.value, &info)) throw std::runtime_error("Cannot identify test file");
  return info;
}
std::vector<MoveResult> Move(CacheStore& store, const std::vector<int64_t>& ids, const fs::path& dest) {
  auto result = store.MoveOut(ids, dest);
  if (result.size() != ids.size()) throw std::runtime_error("Missing move results");
  return result;
}

}  // namespace

TEST(cache_store_round_trip_and_limits) {
  const auto dir = rbtest::TempDir("cache_round_trip");
  auto store = Open(dir, {100, 8, 0});
  auto request = Request("https://Example.test/a.jpg", "image/jpeg", 0, 6);
  request.title = "Photo";
  request.page_url = "https://example.test/";
  request.policy.etag = "\"photo\"";
  request.headers = {{"Content-Type", "image/jpeg"}, {"X-Example", "one"},
                     {"X-Example", "two"}, {"X-Latin", "\xe9"}, {"X-Empty", ""}};
  auto rejected = request;
  rejected.policy.storable = false;
  CHECK(!store->BeginWrite(rejected));
  rejected = request;
  rejected.total_size = 9;
  CHECK(!store->BeginWrite(rejected));

  auto writer = store->BeginWrite(request);
  if (!writer) throw std::runtime_error("BeginWrite failed");
  CHECK(writer->Append("abc", 3));
  CHECK(!store->Find(request.url));
  CHECK(writer->Append("def", 3));
  CHECK(writer->Commit());
  CHECK(!writer->Commit());
  const auto entry = Get(*store, request.url);
  CHECK(entry.complete && entry.kind == Kind::Image);
  CHECK_EQ(entry.total_size, 6);
  CHECK_EQ(entry.stored_bytes, 6);
  CHECK_EQ(entry.segments, 0);
  CHECK_EQ(entry.site, "example.test");
  CHECK_EQ(entry.page_url, request.page_url);
  CHECK_EQ(entry.title, "Photo");
  CHECK(entry.headers == request.headers);
  CHECK_EQ(entry.sha256, rb::Sha256Hex("abcdef"));
  CHECK(store->Covers(entry.id, 0, -1));
  CHECK(!store->Covers(entry.id, 0, 6));
  CHECK(!store->OpenReader(entry.id, -1, 0));
  CHECK_EQ(Read(store->OpenReader(entry.id, 1, 4)), "bcde");
  CHECK(CacheStore::IsFresh(entry, rb::NowSec()));
  store->Refresh(entry.id, 25, "new", "sample");
  const auto refreshed = Get(*store, request.url);
  CHECK(!CacheStore::IsFresh(refreshed, 25));
  CHECK_EQ(refreshed.etag, "new");
  CHECK_EQ(refreshed.last_modified, "sample");

  request.total_size = -1;
  auto overflow = store->BeginWrite(request);
  if (!overflow) throw std::runtime_error("BeginWrite failed");
  CHECK(overflow->Append("12345678", 8));
  CHECK(!overflow->Append("9", 1));
  CHECK(!overflow->Commit());
  {
    auto abandoned = store->BeginWrite(Request("https://example.test/abandoned"));
    if (!abandoned) throw std::runtime_error("BeginWrite failed");
    CHECK(abandoned->Append("data", 4));
  }
  CHECK(!store->Find("https://example.test/abandoned"));
  CHECK_EQ(Files(dir / "tmp"), 0u);
  CHECK_EQ(Read(store->OpenReader(entry.id, 0, -1)), "abcdef");

  const auto empty = Put(*store, Request("https://example.test/empty", "", 0, 0), "");
  CHECK(empty.complete && store->Covers(empty.id, 0, -1));
  CHECK(!store->Covers(empty.id, 0, 0));
  CHECK_EQ(Read(store->OpenReader(empty.id, 0, -1)), "");
}

TEST(cache_store_dedup_and_replacement) {
  const auto dir = rbtest::TempDir("cache_dedup");
  auto store = Open(dir);
  const auto a = Put(*store, Request("https://one.test/a"), "same");
  const auto b = Put(*store, Request("https://two.test/b"), "same");
  CHECK_EQ(Files(dir / "blobs"), 1u);
  CHECK_EQ(a.sha256, b.sha256);
  CHECK_EQ(store->Stats().disk_bytes, 4);
  CHECK_EQ(store->Stats().logical_bytes, 8);
  CHECK(store->Remove({a.id}));
  CHECK(!store->Get(a.id));
  CHECK_EQ(Read(store->OpenReader(b.id, 0, -1)), "same");
  CHECK(fs::exists(Blob(dir, b)));
  auto replacement = Put(*store, Request(b.url), "new");
  CHECK_EQ(replacement.id, b.id);
  CHECK(!fs::exists(Blob(dir, b)));
  CHECK_EQ(Files(dir / "blobs"), 1u);
  CHECK_EQ(store->Stats().disk_bytes, 3);
  CHECK_EQ(store->Stats().logical_bytes, 3);
}

TEST(cache_store_segments_coverage_and_early_termination) {
  const auto dir = rbtest::TempDir("cache_segments");
  auto store = Open(dir);
  auto request = Request("https://video.test/a", "video/mp4", 0, 10);
  auto entry = Put(*store, request, "abc");
  CHECK(!entry.complete && entry.sha256.empty());
  CHECK_EQ(entry.total_size, 10);
  CHECK_EQ(entry.segments, 1);
  CHECK_EQ(entry.stored_bytes, 3);
  request.range_start = 5;
  entry = Put(*store, request, "fghij");
  const auto ranges = store->Coverage(entry.id);
  CHECK_EQ(ranges.size(), 2u);
  if (ranges.size() == 2) {
    CHECK(ranges[0].start == 0 && ranges[0].end == 2);
    CHECK(ranges[1].start == 5 && ranges[1].end == 9);
  }
  CHECK(store->Covers(entry.id, 5, -1));
  CHECK(!store->Covers(entry.id, 0, 9));
  CHECK(!store->OpenReader(entry.id, 2, 5));
  request.range_start = 2;
  entry = Put(*store, request, "cdefg");
  CHECK(entry.complete && entry.sha256.empty());
  CHECK_EQ(entry.segments, 3);
  CHECK_EQ(entry.stored_bytes, 10);
  CHECK_EQ(store->Stats().disk_bytes, 13);
  CHECK_EQ(store->Stats().logical_bytes, 10);
  CHECK_EQ(Read(store->OpenReader(entry.id, 1, 8)), "bcdefghi");
  CHECK(store->Verify(entry.id) == VerifyResult::Incomplete);

  request.policy.etag = "v1";
  request.range_start = 0;
  entry = Put(*store, request, "0123456789");
  CHECK(entry.complete && !entry.sha256.empty());
  CHECK_EQ(entry.segments, 0);
  CHECK_EQ(Files(dir / "segments"), 0u);
  request.policy.etag = "v2";
  request.range_start = 4;
  entry = Put(*store, request, "XYZ");
  CHECK(!entry.complete);
  CHECK(!store->Covers(entry.id, 0, 6));
  CHECK_EQ(Read(store->OpenReader(entry.id, 4, 6)), "XYZ");
}

TEST(cache_store_l1_uses_original_chunk_and_evicts_by_access) {
  const auto dir = rbtest::TempDir("cache_l1");
  auto store = Open(dir, {100, 100, 6});
  auto a = std::make_shared<const std::string>("abc");
  auto b = std::make_shared<const std::string>("def");
  auto c = std::make_shared<const std::string>("ghi");
  auto writer = store->BeginWrite(Request("https://media.test/clip", "video/mp4"));
  if (!writer) throw std::runtime_error("BeginWrite failed");
  CHECK(writer->Append(a));
  CHECK_EQ(a.use_count(), 2);
  CHECK(writer->Append(b));
  CHECK(writer->Commit());
  CHECK_EQ(a.use_count(), 2);
  CHECK_EQ(b.use_count(), 2);
  CHECK_EQ(store->Stats().l1_bytes, 6);
  CHECK_EQ(store->Stats().l1_items, 2);
  const auto entry = Get(*store, "https://media.test/clip");
  CHECK_EQ(Read(store->OpenReader(entry.id, 0, 2)), "abc");
  CHECK_EQ(store->Stats().l1_hits, 1u);
  auto other = store->BeginWrite(Request("https://media.test/sound", "audio/mpeg"));
  if (!other) throw std::runtime_error("BeginWrite failed");
  CHECK(other->Append(c));
  CHECK(other->Commit());
  CHECK_EQ(a.use_count(), 2);
  CHECK_EQ(b.use_count(), 1);
  CHECK_EQ(c.use_count(), 2);
  CHECK_EQ(Read(store->OpenReader(entry.id, 3, 5)), "def");
  CHECK_EQ(store->Stats().l1_misses, 1u);
  CHECK_EQ(Read(store->OpenReader(entry.id, 0, -1)), "abcdef");
  CHECK_EQ(store->Stats().l1_hits, 2u);
  CHECK_EQ(store->Stats().l1_misses, 2u);
  store->SetL1Limit(2);
  CHECK_EQ(a.use_count(), 1);
  CHECK_EQ(c.use_count(), 1);
  CHECK_EQ(store->Stats().l1_items, 0);
  CHECK_EQ(Read(store->OpenReader(entry.id, 0, -1)), "abcdef");
  CHECK_EQ(store->Stats().l1_misses, 3u);
}

TEST(cache_store_expiry_lru_and_active_protection) {
  const auto dir = rbtest::TempDir("cache_evict");
  auto store = Open(dir);
  const auto a = Put(*store, Request("https://cache.test/old"), "aaa");
  auto validated = Request("https://cache.test/validated");
  validated.policy.expires_at = 0;
  validated.policy.etag = "v1";
  const auto v = Put(*store, validated, "vvv");
  const auto pinned = Put(*store, Request("https://cache.test/pinned"), "ppp");
  CHECK(store->Pin(pinned.id, true));
  const auto active = Put(*store, Request("https://cache.test/active"), "rrr");
  const auto reader = store->OpenReader(active.id, 0, -1);
  const auto writing = Put(*store, Request("https://cache.test/writing"), "www");
  auto writer = store->BeginWrite(Request(writing.url));
  CHECK(writer != nullptr);
  auto expiry = Request("https://cache.test/expired");
  expiry.policy.expires_at = rb::NowSec() - 1;
  const auto expired = Put(*store, expiry, "eee");
  // Touch the oldest fresh item, so the validator-backed entry becomes LRU.
  CHECK_EQ(Read(store->OpenReader(a.id, 0, -1)), "aaa");
  store->SetLimits({15, 100, 0});
  CHECK(!store->Get(expired.id));
  CHECK(store->Get(a.id) && store->Get(v.id));
  store->SetLimits({12, 100, 0});
  CHECK(!store->Get(v.id));
  CHECK(store->Get(a.id));
  store->SetLimits({3, 100, 0});
  CHECK(!store->EvictToFit());
  CHECK(!store->Get(a.id));
  CHECK(store->Get(pinned.id) && store->Get(active.id) && store->Get(writing.id));
  CHECK_EQ(store->Stats().evictions, 3u);
  CHECK_EQ(Read(reader), "rrr");
  writer.reset();
  store->SetLimits({12, 100, 0});
  Put(*store, Request("https://cache.test/new"), "new");
  CHECK(store->Get(writing.id));
  auto newest = store->BeginWrite(Request("https://cache.test/newest"));
  if (!newest) throw std::runtime_error("BeginWrite failed");
  CHECK(newest->Append("last", 4));
  CHECK(newest->Commit());
  CHECK(!store->Get(writing.id));
  CHECK_EQ(store->Stats().evictions, 5u);
}

TEST(cache_store_reader_survives_explicit_removal_and_replacement) {
  const auto dir = rbtest::TempDir("cache_reader_lifetime");
  auto store = Open(dir);
  const auto entry = Put(*store, Request("https://cache.test/clip", "video/mp4"), "old data");
  const auto reader = store->OpenReader(entry.id, 0, -1);
  const auto replacement = Put(*store, Request(entry.url, "video/mp4"), "new data");
  const auto second = store->OpenReader(replacement.id, 0, -1);
  CHECK(store->Remove({replacement.id}));
  CHECK(!store->Get(replacement.id));
  const auto revived = Put(*store, Request(entry.url, "video/mp4"), "old data");
  CHECK(revived.id != entry.id);
  CHECK_EQ(Read(store->OpenReader(revived.id, 0, -1)), "old data");
  CHECK_EQ(Read(reader), "old data");
  CHECK_EQ(Read(second), "new data");
  CHECK(!store->OpenReader(entry.id, 0, -1));
}

TEST(cache_store_reopen_and_orphan_cleanup) {
  const auto dir = rbtest::TempDir("cache_reopen");
  auto store = Open(dir);
  CHECK(!CacheStore::Open(dir, {}));
  const auto keep = Put(*store, Request("https://cache.test/keep"), "keep");
  const auto missing = Put(*store, Request("https://cache.test/missing"), "missing");
  const auto segment = Put(*store, Request("https://cache.test/segment", "video/mp4", 3, 9), "seg");
  CHECK(store->Pin(keep.id, true));
  store.reset();
  CHECK(fs::remove(Blob(dir, missing)));
  File(dir / "tmp" / "aborted", "aborted");
  File(dir / "blobs" / "orphan", "orphan");
  File(dir / "segments" / "orphan", "orphan");
  const auto incomplete_dir = dir / "segments" / std::to_string(segment.id);
  for (const auto& file : fs::directory_iterator(incomplete_dir)) CHECK(fs::remove(file.path()));
  store = Open(dir);
  CHECK(!store->Get(missing.id) && !store->Get(segment.id));
  CHECK(Get(*store, keep.url).pinned);
  CHECK_EQ(Read(store->OpenReader(keep.id, 0, -1)), "keep");
  CHECK_EQ(Files(dir / "tmp"), 0u);
  CHECK_EQ(Files(dir / "blobs"), 1u);
  CHECK_EQ(Files(dir / "segments"), 0u);
  CHECK_EQ(store->Stats().disk_bytes, 4);
}

TEST(cache_store_query_site_stats_and_clear) {
  const auto dir = rbtest::TempDir("cache_query");
  auto store = Open(dir);
  auto first = Request("https://one.test/a", "image/png");
  first.title = "Zebra Z\xc3\x9cRICH";
  auto second = Request("https://one.test/b", "text/plain");
  second.title = "ALPHA";
  const auto a = Put(*store, first, "abc");
  const auto b = Put(*store, second, "b");
  const auto c = Put(*store, Request("https://two.test/c", "video/mp4", 3, 10), "xyz");
  CHECK(store->Pin(a.id, true));
  QueryOptions options;
  options.sort = QueryOptions::Sort::Name;
  options.ascending = true;
  options.site = "ONE.test";
  options.complete_only = true;
  options.limit = 1;
  auto rows = store->Query(options);
  CHECK(rows.size() == 1 && rows[0].id == b.id);
  options.offset = 1;
  rows = store->Query(options);
  CHECK(rows.size() == 1 && rows[0].id == a.id);
  options.offset = 0;
  options.pinned_only = true;
  options.kinds = {Kind::Image};
  options.search = "z\xc3\xbcrich";
  rows = store->Query(options);
  CHECK(rows.size() == 1 && rows[0].id == a.id);
  options = {};
  options.partial_only = true;
  options.search = "VIDEO/";
  rows = store->Query(options);
  CHECK(rows.size() == 1 && rows[0].id == c.id);
  CHECK_EQ(Read(store->OpenReader(a.id, 0, -1)), "abc");
  rows = store->Query();
  CHECK(!rows.empty() && rows.front().id == a.id);
  const auto sites = store->Sites();
  CHECK_EQ(sites.size(), 2u);
  CHECK(!sites.empty() && sites[0].site == "one.test" && sites[0].bytes == 4 && sites[0].entries == 2);
  const auto stats = store->Stats();
  CHECK_EQ(stats.complete, 2);
  CHECK_EQ(stats.partial, 1);
  CHECK_EQ(stats.per_kind_bytes[static_cast<size_t>(Kind::Document)], 1);
  CHECK(store->Clear({ClearScope::Site, "two.test"}));
  CHECK(!store->Get(c.id));
  CHECK(store->Clear({ClearScope::Kind, {}, Kind::Document}));
  CHECK(!store->Get(b.id));
  CHECK(store->Clear({ClearScope::Unpinned}));
  CHECK(store->Get(a.id));
  CHECK(store->Clear({ClearScope::OlderThan, {}, Kind::File, 60}));
  CHECK(store->Get(a.id));
  CHECK(store->Clear({ClearScope::All}));
  CHECK_EQ(store->Stats().entries, 0);
}

TEST(cache_store_simultaneous_segment_writes) {
  const auto dir = rbtest::TempDir("cache_concurrent");
  auto store = Open(dir);
  std::atomic<int> successes = 0;
  std::vector<std::jthread> threads;
  for (int64_t i = 0; i < 8; ++i) {
    threads.emplace_back([&, i] {
      auto writer = store->BeginWrite(Request("https://video.test/concurrent", "video/mp4", i * 2, 16));
      const std::string chunk(2, static_cast<char>('a' + i));
      if (writer && writer->Append(chunk.data(), chunk.size()) && writer->Commit()) ++successes;
    });
  }
  threads.clear();
  CHECK_EQ(successes.load(), 8);
  const auto entry = Get(*store, "https://video.test/concurrent");
  CHECK(entry.complete);
  CHECK_EQ(entry.segments, 8);
  CHECK_EQ(Read(store->OpenReader(entry.id, 0, -1)), "aabbccddeeffgghh");
}

TEST(cache_store_verify_removes_corruption) {
  const auto dir = rbtest::TempDir("cache_verify");
  auto store = Open(dir);
  auto entry = Put(*store, Request("https://cache.test/a"), "right");
  CHECK(store->Verify(entry.id) == VerifyResult::Ok);
  File(Blob(dir, entry), "wrong");
  CHECK(store->Verify(entry.id) == VerifyResult::Corrupt);
  CHECK(!store->Get(entry.id));
  CHECK(!fs::exists(Blob(dir, entry)));
  CHECK(store->Verify(entry.id) == VerifyResult::NotFound);
}

TEST(cache_move_same_volume_conflicts_and_content_disposition) {
  const auto base = rbtest::TempDir("cache_move_names");
  const auto dir = base / "cache";
  const auto dest = base / "dest";
  fs::create_directory(dest);
  File(dest / "film.mp4", "existing");
  auto store = Open(dir);
  auto request = Request("https://one.test/ignored", "video/mp4");
  request.headers = {{"Content-Disposition", "attachment; filename=\"ignored.mp4\"; filename*=UTF-8'en'film"}};
  const auto a = Put(*store, request, "first");
  request = Request("https://one.test/second", "video/mp4");
  request.headers = {{"content-disposition", "inline; foo=\"x;y\"; filename=\"film.mp4\""}};
  const auto b = Put(*store, request, "second");
  const auto c = Put(*store, Request("https://two.test/a%20b?ignore=1", "text/plain"), "third");
  const auto d = Put(*store, Request("https://two.test/", "application/pdf"), "fourth");
  request = Request("https://three.test/ignored", "text/plain");
  request.headers = {{"Content-Disposition", "attachment; filename=ignored; filename*=UTF-8''caf%C3%A9"}};
  const auto unicode = Put(*store, request, "fifth");
  const auto original = Identity(Blob(dir, a));

  const auto moved = Move(*store, {a.id, b.id, c.id, d.id, unicode.id}, dest);
  CHECK(moved[0].status == MoveResult::Moved && moved[1].status == MoveResult::Moved);
  CHECK(moved[2].status == MoveResult::Moved && moved[3].status == MoveResult::Moved);
  CHECK(moved[4].status == MoveResult::Moved);
  CHECK_EQ(moved[0].dest.filename().string(), "film (2).mp4");
  CHECK_EQ(moved[1].dest.filename().string(), "film (3).mp4");
  CHECK_EQ(moved[2].dest.filename().string(), "a b.txt");
  CHECK_EQ(moved[3].dest.filename().string(), "two.test-" + std::to_string(d.id) + ".pdf");
  CHECK(moved[4].dest.filename() == fs::path(L"caf\u00e9.txt"));
  CHECK_EQ(Contents(dest / "film.mp4"), "existing");
  CHECK_EQ(Contents(moved[0].dest), "first");
  CHECK_EQ(Contents(moved[1].dest), "second");
  const auto final_file = Identity(moved[0].dest);
  CHECK(final_file.nFileIndexHigh == original.nFileIndexHigh && final_file.nFileIndexLow == original.nFileIndexLow);
  CHECK_EQ(store->Stats().entries, 0);
  CHECK_EQ(Files(dir / "blobs"), 0u);
  CHECK_EQ(Files(dest), 6u);
}

TEST(cache_move_busy_incomplete_and_dedup_group) {
  const auto base = rbtest::TempDir("cache_move_group");
  const auto dest = base / "dest";
  auto store = Open(base / "cache");
  const auto a = Put(*store, Request("https://one.test/a"), "shared");
  const auto b = Put(*store, Request("https://two.test/b"), "shared");
  const auto partial = Put(*store, Request("https://one.test/part", "video/mp4", 2, 8), "part");
  auto reader = store->OpenReader(b.id, 0, -1);
  CHECK(reader != nullptr);
  auto result = Move(*store, {a.id, b.id, partial.id, -2}, dest);
  CHECK(result[0].status == MoveResult::Busy && result[1].status == MoveResult::Busy);
  CHECK(result[2].status == MoveResult::Incomplete);
  CHECK(result[3].status == MoveResult::NotFound);
  CHECK(!fs::exists(dest));
  reader.reset();
  {
    auto writer = store->BeginWrite(Request(a.url));
    CHECK(writer != nullptr);
    CHECK(Move(*store, {a.id}, dest)[0].status == MoveResult::Busy);
  }
  result = Move(*store, {a.id, b.id}, dest);
  CHECK(result[0].status == MoveResult::Moved);
  CHECK(result[0].also_removed == std::vector<int64_t>{b.id});
  CHECK(result[1].status == MoveResult::NotFound);
  CHECK(!store->Get(a.id) && !store->Get(b.id));
  CHECK(store->Get(partial.id));
  CHECK_EQ(Contents(result[0].dest), "shared");
  CHECK_EQ(Files(dest), 1u);
}

TEST(cache_move_integrity_and_destination_failure_preserve_state) {
  const auto base = rbtest::TempDir("cache_move_errors");
  const auto dir = base / "cache";
  const auto dest = base / "dest";
  fs::create_directory(dest);
  auto store = Open(dir);
  auto corrupt = Put(*store, Request("https://one.test/corrupt"), "right");
  File(Blob(dir, corrupt), "wrong");
  auto result = Move(*store, {corrupt.id}, dest);
  CHECK(result[0].status == MoveResult::IntegrityFailed);
  CHECK(!store->Get(corrupt.id) && !fs::exists(Blob(dir, corrupt)));
  CHECK_EQ(Files(dest), 0u);
  const auto good = Put(*store, Request("https://one.test/good"), "keep this");
  File(base / "not-a-folder", "original");
  result = Move(*store, {good.id}, base / "not-a-folder" / "child");
  CHECK(result[0].status == MoveResult::IoError);
  CHECK(store->Get(good.id) && fs::exists(Blob(dir, good)));
  CHECK_EQ(Read(store->OpenReader(good.id, 0, -1)), "keep this");
  CHECK_EQ(Contents(base / "not-a-folder"), "original");
  CHECK_EQ(Files(dest), 0u);
}

TEST(cache_move_rolls_back_rename_when_index_rejects_removal) {
  const auto base = rbtest::TempDir("cache_move_index_failure");
  const auto dir = base / "cache";
  const auto dest = base / "dest";
  auto store = Open(dir);
  const auto entry = Put(*store, Request("https://one.test/rollback.bin"), "same file");
  const auto original = Identity(Blob(dir, entry));

  sqlite3* handle = nullptr;
  const auto index = rb::WideToUtf8((dir / "index.sqlite").native());
  const auto status = sqlite3_open_v2(index.c_str(), &handle, SQLITE_OPEN_READWRITE, nullptr);
  const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(handle, sqlite3_close);
  if (status != SQLITE_OK) throw std::runtime_error("Cannot open test index");
  const auto sql = "CREATE TRIGGER reject_move BEFORE DELETE ON entry "
                   "BEGIN SELECT raise(ABORT, 'test index failure'); END";
  if (sqlite3_exec(db.get(), sql, nullptr, nullptr, nullptr) != SQLITE_OK)
    throw std::runtime_error("Cannot inject index failure");

  const auto failed = Move(*store, {entry.id}, dest);
  CHECK(failed[0].status == MoveResult::IoError);
  CHECK(failed[0].message.find("test index failure") != std::string::npos);
  CHECK(store->Get(entry.id));
  CHECK_EQ(Files(dest), 0u);
  CHECK_EQ(Read(store->OpenReader(entry.id, 0, -1)), "same file");
  const auto restored = Identity(Blob(dir, entry));
  CHECK(restored.nFileIndexHigh == original.nFileIndexHigh && restored.nFileIndexLow == original.nFileIndexLow);
  CHECK_EQ(sqlite3_exec(db.get(), "DROP TRIGGER reject_move", nullptr, nullptr, nullptr), SQLITE_OK);
  CHECK(Move(*store, {entry.id}, dest)[0].status == MoveResult::Moved);
}

TEST(cache_move_segment_assembly_and_rollback) {
  const auto base = rbtest::TempDir("cache_move_segments");
  const auto dir = base / "cache";
  const auto dest = base / "dest";
  auto store = Open(dir);
  auto request = Request("https://video.test/a", "video/mp4", 0, 10);
  Put(*store, request, "abcde");
  request.range_start = 3;
  auto entry = Put(*store, request, "defghij");
  CHECK(entry.complete && entry.sha256.empty());
  const auto segment_dir = dir / "segments" / std::to_string(entry.id);
  std::vector<fs::path> paths;
  for (const auto& item : fs::directory_iterator(segment_dir)) paths.push_back(item.path());
  if (paths.size() != 2) throw std::runtime_error("Missing segment test files");
  {
    const Handle locked(paths[1], FILE_SHARE_READ);
    auto result = Move(*store, {entry.id}, dest);
    CHECK(result[0].status == MoveResult::IoError);
    CHECK(store->Get(entry.id));
    CHECK_EQ(Files(segment_dir), 2u);
    CHECK_EQ(Files(dest), 0u);
    CHECK_EQ(Files(dir / "tmp"), 0u);
  }
  const auto result = Move(*store, {entry.id}, dest);
  CHECK(result[0].status == MoveResult::Moved);
  CHECK_EQ(Contents(result[0].dest), "abcdefghij");
  CHECK(!store->Get(entry.id));
  CHECK_EQ(Files(segment_dir), 0u);
  CHECK_EQ(Files(dest), 1u);
}

TEST(cache_move_cross_volume) {
  wchar_t other_volume[32768]{};
  const auto length = GetEnvironmentVariableW(L"RB_TEST_OTHER_VOLUME", other_volume,
                                                static_cast<DWORD>(std::size(other_volume)));
  if (length == 0) {
    std::cout << "    SKIPPED RB_TEST_OTHER_VOLUME is unset\n";
    return;
  }
  if (length >= std::size(other_volume)) throw std::runtime_error("Cross-volume test path is too long");
  const auto dir = rbtest::TempDir("cache_move_cross_volume");
  auto store = Open(dir);
  const auto entry = Put(*store, Request("https://one.test/cross.bin"), "different volume");
  const auto source_info = Identity(Blob(dir, entry));
  const auto dest = fs::path(other_volume) /
      (L"rb-cache-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(rb::NowMs()));
  if (!fs::create_directory(dest)) throw std::runtime_error("Cross-volume test directory already exists");
  struct Cleanup {
    fs::path path;
    ~Cleanup() {
      std::error_code ec;
      fs::remove(path / "cross.bin", ec);
      fs::remove(path, ec);
    }
  } cleanup{dest};
  const auto result = Move(*store, {entry.id}, dest);
  CHECK(result[0].status == MoveResult::Moved);
  CHECK_EQ(Contents(result[0].dest), "different volume");
  CHECK(Identity(result[0].dest).dwVolumeSerialNumber != source_info.dwVolumeSerialNumber);
  CHECK(!store->Get(entry.id) && !fs::exists(Blob(dir, entry)));
  CHECK_EQ(Files(dest), 1u);
}

