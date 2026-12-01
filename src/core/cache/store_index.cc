#include "cache/store_internal.h"
#include "json.hpp"

#include <algorithm>
#include <cstring>
#include <limits>

namespace rb::cache {
using namespace detail;

namespace {
constexpr char columns[] =
    "id,url,site,mime,page_url,title,kind,total_size,stored_bytes,complete,sha256,"
    "created,last_access,expires_at,pinned,segments,etag,last_modified,headers";

Entry Decode(const Statement& row) {
  Entry entry;
  entry.id = row.Int(0);
  entry.url = row.Text(1);
  entry.site = row.Text(2);
  entry.mime = row.Text(3);
  entry.page_url = row.Text(4);
  entry.title = row.Text(5);
  entry.kind = static_cast<Kind>(row.Int(6));
  entry.total_size = row.Int(7);
  entry.stored_bytes = row.Int(8);
  entry.complete = row.Int(9) != 0;
  entry.sha256 = row.Text(10);
  entry.created = row.Int(11);
  entry.last_access = row.Int(12);
  entry.expires_at = row.Int(13);
  entry.pinned = row.Int(14) != 0;
  entry.segments = static_cast<int>(row.Int(15));
  entry.etag = row.Text(16);
  entry.last_modified = row.Text(17);
  const auto encoded = nlohmann::json::parse(row.Text(18)).get<Headers>();
  const auto decode = [](const std::string& field) {
    if (field.empty()) return std::string();
    auto decoded = Base64Decode(field);
    if (!decoded) throw std::runtime_error("Invalid cached header");
    return std::move(*decoded);
  };
  for (const auto& [name, value] : encoded)
    entry.headers.emplace_back(decode(name), decode(value));
  return entry;
}
// Remove orphan files before their parent directories. Do not descend into
// junctions or symbolic links found inside cache-owned directories.
void Prune(const fs::path& root, const std::set<fs::path>& keep) {
  std::vector<fs::path> directories;
  for (auto it = fs::recursive_directory_iterator(root); it != fs::recursive_directory_iterator(); ++it) {
    const auto& item = *it;
    if (IsReparsePoint(item.path())) {
      it.disable_recursion_pending();
      fs::remove(item.path());
    } else if (item.is_directory()) {
      directories.push_back(item.path());
    } else if (!keep.contains(item.path())) {
      fs::remove(item.path());
    }
  }
  for (auto it = directories.rbegin(); it != directories.rend(); ++it)
    if (fs::is_empty(*it)) fs::remove(*it);
}

}  // namespace

std::string detail::EncodeHeaders(const Headers& headers) {
  Headers encoded;
  encoded.reserve(headers.size());
  for (const auto& [name, value] : headers)
    encoded.emplace_back(Base64Encode(name), Base64Encode(value));
  return nlohmann::json(encoded).dump();
}

CacheStore::State::~State() { if (db) sqlite3_close(db); }

void CacheStore::State::Init() {
  for (const auto* folder : {L"blobs", L"segments", L"tmp"})
    EnsureCacheDirectory(dir / folder);
  for (const auto* name : {L"store.lock", L"index.sqlite", L"index.sqlite-wal", L"index.sqlite-shm"})
    if (IsReparsePoint(dir / name)) throw std::runtime_error("Cache index or lock is a reparse point");
  lock = File(CreateFileW((dir / L"store.lock").c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                          nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!lock) throw std::runtime_error("Cannot lock the cache directory");
  const auto index = WideToUtf8((dir / L"index.sqlite").native());
  if (sqlite3_open_v2(index.c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK)
    throw std::runtime_error(db ? sqlite3_errmsg(db) : "Cannot open cache index");
  sqlite3_busy_timeout(db, 5000);
  Sql(db, "PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL; PRAGMA foreign_keys=ON");
  Sql(db, R"sql(
    CREATE TABLE IF NOT EXISTS blob (
      sha256 TEXT PRIMARY KEY, bytes INTEGER NOT NULL, refs INTEGER NOT NULL DEFAULT 0
    );
    CREATE TABLE IF NOT EXISTS entry (
      id INTEGER PRIMARY KEY AUTOINCREMENT, url TEXT NOT NULL UNIQUE,
      site TEXT NOT NULL, mime TEXT NOT NULL, page_url TEXT NOT NULL, title TEXT NOT NULL,
      kind INTEGER NOT NULL, total_size INTEGER NOT NULL, stored_bytes INTEGER NOT NULL DEFAULT 0,
      complete INTEGER NOT NULL DEFAULT 0, sha256 TEXT NOT NULL DEFAULT '',
      created INTEGER NOT NULL, last_access INTEGER NOT NULL, access_seq INTEGER NOT NULL,
      expires_at INTEGER NOT NULL, pinned INTEGER NOT NULL DEFAULT 0,
      segments INTEGER NOT NULL DEFAULT 0, etag TEXT NOT NULL, last_modified TEXT NOT NULL,
      headers TEXT NOT NULL
    );
    CREATE TABLE IF NOT EXISTS segment (
      id INTEGER PRIMARY KEY AUTOINCREMENT,
      entry_id INTEGER NOT NULL REFERENCES entry(id) ON DELETE CASCADE,
      start INTEGER NOT NULL, end INTEGER NOT NULL
    );
    CREATE INDEX IF NOT EXISTS segment_ranges ON segment(entry_id,start,end DESC,id DESC);
    CREATE INDEX IF NOT EXISTS entry_blob ON entry(sha256);
    CREATE TRIGGER IF NOT EXISTS ref_insert AFTER INSERT ON entry BEGIN
      UPDATE blob SET refs=refs+1 WHERE sha256=new.sha256;
    END;
    CREATE TRIGGER IF NOT EXISTS ref_update AFTER UPDATE OF sha256 ON entry
    WHEN old.sha256<>new.sha256 BEGIN
      UPDATE blob SET refs=refs-1 WHERE sha256=old.sha256;
      UPDATE blob SET refs=refs+1 WHERE sha256=new.sha256;
    END;
    CREATE TRIGGER IF NOT EXISTS ref_delete AFTER DELETE ON entry BEGIN
      UPDATE blob SET refs=refs-1 WHERE sha256=old.sha256;
    END;
  )sql");
  Recover();
  Statement clock(db, "SELECT coalesce(max(access_seq),0) FROM entry");
  if (clock.Step()) access_clock = clock.Int(0);
}

void CacheStore::State::Recover() {
  Prune(dir / L"tmp", {});
  std::vector<int64_t> missing;
  std::set<fs::path> referenced;
  for (const auto& entry : Entries()) {
    const auto parts = Parts(entry);
    const bool absent = parts.empty() || std::any_of(parts.begin(), parts.end(), [](const Part& part) {
      return IsReparsePoint(part.file.parent_path()) || IsReparsePoint(part.file) ||
             !fs::is_regular_file(part.file);
    });
    if (absent) missing.push_back(entry.id);
    else for (const auto& part : parts) referenced.insert(part.file);
  }
  Remove(missing);
  // An interrupted commit may have installed files before publishing their rows.
  for (const auto* folder : {L"blobs", L"segments"}) Prune(dir / folder, referenced);
}

fs::path CacheStore::State::Blob(const std::string& hash) const {
  if (hash.size() != 64 || hash.find_first_not_of("0123456789abcdef") != hash.npos)
    throw std::runtime_error("Invalid blob hash in cache index");
  return dir / L"blobs" / hash.substr(0, 2) / hash;
}
fs::path CacheStore::State::Segment(int64_t entry_id, int64_t segment_id) const {
  return dir / L"segments" / std::to_wstring(entry_id) / std::to_wstring(segment_id);
}

std::optional<Entry> CacheStore::State::Lookup(const char* column, int64_t id, const std::string& url) {
  const std::string sql = std::string("SELECT ") + columns + " FROM entry WHERE " + column + "=?";
  Statement row(db, sql.c_str());
  if (*column == 'i') row.Bind(1, id);
  else row.Bind(1, url);
  if (!row.Step()) return {};
  return Decode(row);
}
std::vector<Entry> CacheStore::State::Entries() {
  const std::string sql = std::string("SELECT ") + columns + " FROM entry ORDER BY id";
  Statement rows(db, sql.c_str());
  std::vector<Entry> entries;
  while (rows.Step()) entries.push_back(Decode(rows));
  return entries;
}
std::vector<Entry> CacheStore::State::EntriesByAccess(bool ascending) {
  const auto sql = std::string("SELECT ") + columns +
                   (ascending ? " FROM entry ORDER BY access_seq" : " FROM entry ORDER BY access_seq DESC");
  Statement rows(db, sql.c_str());
  std::vector<Entry> entries;
  while (rows.Step()) entries.push_back(Decode(rows));
  return entries;
}
std::vector<Part> CacheStore::State::Parts(const Entry& entry) {
  if (!entry.sha256.empty()) return {{0, entry.stored_bytes, Blob(entry.sha256)}};
  Statement rows(db, "SELECT id,start,end FROM segment WHERE entry_id=? ORDER BY start,end DESC,id DESC");
  rows.Bind(1, entry.id);
  std::vector<Part> parts;
  while (rows.Step())
    parts.push_back({rows.Int(1), rows.Int(2), Segment(entry.id, rows.Int(0))});
  return parts;
}
bool CacheStore::State::Busy(const Entry& entry) const {
  return readers.contains(entry.id) || writers.contains(entry.url) || moving.contains(entry.id);
}
void CacheStore::State::DropSegments(int64_t id, RemovedFiles& removed) {
  Statement rows(db, "SELECT id FROM segment WHERE entry_id=?");
  rows.Bind(1, id);
  while (rows.Step()) removed.paths.push_back(Segment(id, rows.Int(0)));
  Statement deletion(db, "DELETE FROM segment WHERE entry_id=?");
  deletion.Bind(1, id);
  deletion.Step();
}
void CacheStore::State::DeleteRows(const std::vector<int64_t>& ids, RemovedFiles& removed) {
  for (const auto id : ids) {
    DropSegments(id, removed);
    Statement deletion(db, "DELETE FROM entry WHERE id=?");
    deletion.Bind(1, id);
    deletion.Step();
    if (sqlite3_changes(db) != 0) removed.ids.push_back(id);
  }
  CollectBlobs(removed);
}
void CacheStore::State::CollectBlobs(RemovedFiles& removed) {
  Statement blobs(db, "SELECT sha256 FROM blob WHERE refs=0");
  while (blobs.Step()) removed.paths.push_back(Blob(blobs.Text(0)));
  Sql(db, "DELETE FROM blob WHERE refs=0");
}
void CacheStore::State::FinishRemoval(const RemovedFiles& removed) noexcept {
  for (const auto& path : removed.paths) {
    try {
      if (!IsReparsePoint(path.parent_path())) DeleteFileQuiet(path);
    } catch (...) { /* The next open also removes unreferenced files. */ }
  }
  for (const auto id : removed.ids) DropChunks(id);
}
void CacheStore::State::Remove(const std::vector<int64_t>& ids) {
  RemovedFiles removed;
  Transaction transaction(db);
  DeleteRows(ids, removed);
  transaction.Commit();
  FinishRemoval(removed);
}
int64_t CacheStore::State::DiskBytes() {
  Statement bytes(db, "SELECT coalesce((SELECT sum(bytes) FROM blob),0)"
                       "+coalesce((SELECT sum(end-start) FROM segment),0)");
  return bytes.Step() ? bytes.Int(0) : 0;
}
void CacheStore::State::Evict() {
  if (DiskBytes() <= limits.max_disk_bytes) return;
  Statement rows(db, "SELECT id,url FROM entry WHERE pinned=0 ORDER BY "
                     "CASE WHEN expires_at<=? AND etag='' AND last_modified='' THEN 0 ELSE 1 END,"
                     "access_seq,id");
  rows.Bind(1, NowSec());
  std::vector<int64_t> candidates;
  while (rows.Step()) {
    const auto id = rows.Int(0);
    if (!readers.contains(id) && !writers.contains(rows.Text(1)) && !moving.contains(id))
      candidates.push_back(id);
  }
  for (const auto id : candidates) {
    Remove({id});
    ++evictions;
    if (DiskBytes() <= limits.max_disk_bytes) break;
  }
}
int64_t CacheStore::State::Touch() { return ++access_clock; }

void CacheStore::State::EraseChunk(ChunkList::iterator chunk) noexcept {
  chunk_bytes -= static_cast<int64_t>(chunk->data->size());
  chunk_index.erase({chunk->id, chunk->offset});
  chunks.erase(chunk);
}
void CacheStore::State::DropChunks(int64_t id) noexcept {
  auto it = chunk_index.lower_bound({id, 0});
  while (it != chunk_index.end() && it->first.first == id) {
    auto chunk = (it++)->second;
    EraseChunk(chunk);
  }
}
void CacheStore::State::TrimChunks(int64_t max) noexcept {
  while (chunk_bytes > max) EraseChunk(std::prev(chunks.end()));
}
void CacheStore::State::PutChunk(int64_t token, int64_t offset, std::shared_ptr<const std::string> data) {
  if (data->empty() || data->size() > static_cast<uint64_t>(limits.l1_bytes)) return;
  const auto size = static_cast<int64_t>(data->size());
  TrimChunks(limits.l1_bytes - size);
  chunks.push_front({token, offset, std::move(data), {}});
  try {
    chunk_index.emplace(ChunkKey{token, offset}, chunks.begin());
  } catch (...) {
    chunks.pop_front();
    throw;
  }
  chunk_bytes += size;
}
void CacheStore::State::PublishChunks(int64_t token, int64_t id, const fs::path& file) {
  auto it = chunk_index.lower_bound({token, 0});
  while (it != chunk_index.end() && it->first.first == token) {
    auto chunk = it->second;
    chunk->file = file;
    const ChunkKey key{id, chunk->offset};
    if (const auto previous = chunk_index.find(key); previous != chunk_index.end()) EraseChunk(previous->second);
    auto node = chunk_index.extract(it++);
    node.key() = key;
    chunk->id = id;
    chunk_index.insert(std::move(node));
  }
}
bool CacheStore::State::ReadChunk(int64_t id, const fs::path& file, int64_t offset, void* buf, DWORD& count) {
  auto next = chunk_index.upper_bound({id, offset});
  for (auto it = next; it != chunk_index.begin();) {
    auto chunk = (--it)->second;
    if (chunk->id != id) break;
    if (chunk->file != file) continue;
    const auto relative = static_cast<size_t>(offset - chunk->offset);
    if (relative >= chunk->data->size()) break;
    count = static_cast<DWORD>(std::min<size_t>(count, chunk->data->size() - relative));
    std::memcpy(buf, chunk->data->data() + relative, count);
    chunks.splice(chunks.begin(), chunks, chunk);
    ++hits;
    return true;
  }
  while (next != chunk_index.end() && next->first.first == id && next->first.second - offset < count) {
    if (next->second->file == file) {
      count = static_cast<DWORD>(next->first.second - offset);
      break;
    }
    ++next;
  }
  ++misses;
  return false;
}

}  // namespace rb::cache

