#pragma once
#include "cache/cache_store.h"
#include "common/util.h"

#include <windows.h>
#include "sqlite3.h"

#include <list>
#include <map>
#include <mutex>
#include <stdexcept>

namespace rb::cache {

namespace fs = std::filesystem;

namespace detail {

class Statement {
 public:
  Statement(sqlite3* db, const char* sql);
  ~Statement() { sqlite3_finalize(stmt_); }
  Statement(const Statement&) = delete;
  Statement& operator=(const Statement&) = delete;
  void Bind(int index, int64_t value);
  void Bind(int index, const std::string& value);
  bool Step();
  int64_t Int(int index) const { return sqlite3_column_int64(stmt_, index); }
  std::string Text(int index) const;

 private:
  sqlite3_stmt* stmt_ = nullptr;
};

void Sql(sqlite3* db, const char* sql);
Limits NormalizeLimits(Limits limits);
std::string EncodeHeaders(const Headers& headers);
class Transaction {
 public:
  explicit Transaction(sqlite3* db) : db_(db) { Sql(db_, "BEGIN IMMEDIATE"); }
  ~Transaction() { if (db_) sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr); }
  void Commit() { Sql(db_, "COMMIT"); db_ = nullptr; }

 private:
  sqlite3* db_;
};

class File {
 public:
  explicit File(HANDLE handle = INVALID_HANDLE_VALUE) noexcept : handle_(handle) {}
  ~File() { Close(); }
  File(File&& other) noexcept : handle_(std::exchange(other.handle_, INVALID_HANDLE_VALUE)) {}
  File& operator=(File&& other) noexcept {
    Close();
    handle_ = std::exchange(other.handle_, INVALID_HANDLE_VALUE);
    return *this;
  }
  explicit operator bool() const noexcept { return handle_ != INVALID_HANDLE_VALUE; }
  HANDLE get() const noexcept { return handle_; }
  void Close() noexcept { if (*this) CloseHandle(std::exchange(handle_, INVALID_HANDLE_VALUE)); }

 private:
  HANDLE handle_;
};
File OpenRead(const fs::path& path);
bool Write(File& file, const void* data, size_t size);
bool ReadAt(File& file, int64_t offset, void* data, DWORD size);
std::optional<std::string> HashFile(File& file);
void DeleteFileQuiet(const fs::path& path) noexcept;
bool IsReparsePoint(const fs::path& path) noexcept;
void EnsureCacheDirectory(const fs::path& path);

struct Part {
  int64_t start, end;  // Half-open.
  fs::path file;
};
struct Slice {
  int64_t start, end, file_start;
  fs::path path;
};
std::vector<ByteRange> MergeCoverage(const std::vector<Part>& parts);
std::optional<std::vector<Slice>> ReadPlan(const std::vector<Part>& parts, int64_t start, int64_t end);

struct RemovedFiles {
  std::vector<fs::path> paths;
  std::vector<int64_t> ids;
};

}  // namespace detail

struct CacheStore::State {
  ~State();
  void Init();
  void Recover();
  fs::path Blob(const std::string& hash) const;
  fs::path Segment(int64_t entry_id, int64_t segment_id) const;
  std::optional<Entry> Lookup(const char* column, int64_t id, const std::string& url = {});
  std::vector<Entry> Entries();
  std::vector<Entry> EntriesByAccess(bool ascending);
  std::vector<detail::Part> Parts(const Entry& entry);
  bool Busy(const Entry& entry) const;
  void DeleteRows(const std::vector<int64_t>& ids, detail::RemovedFiles& removed);
  void DropSegments(int64_t id, detail::RemovedFiles& removed);
  void CollectBlobs(detail::RemovedFiles& removed);
  void FinishRemoval(const detail::RemovedFiles& removed) noexcept;
  void Remove(const std::vector<int64_t>& ids);
  int64_t DiskBytes();
  void Evict();
  int64_t Touch();

  void PutChunk(int64_t token, int64_t offset, std::shared_ptr<const std::string> data);
  void PublishChunks(int64_t token, int64_t id, const fs::path& file);
  void DropChunks(int64_t id) noexcept;
  void TrimChunks(int64_t max) noexcept;
  // On a miss, limit disk I/O to the next cached chunk of the same file.
  bool ReadChunk(int64_t id, const fs::path& file, int64_t offset, void* buf, DWORD& count);

  struct Chunk {
    int64_t id, offset;
    std::shared_ptr<const std::string> data;
    fs::path file;
  };
  using ChunkList = std::list<Chunk>;
  using ChunkKey = std::pair<int64_t, int64_t>;
  void EraseChunk(ChunkList::iterator chunk) noexcept;

  std::mutex mutex;
  fs::path dir;
  Limits limits;
  detail::File lock;
  sqlite3* db = nullptr;
  std::map<int64_t, size_t> readers;
  std::map<std::string, size_t> writers;
  std::set<int64_t> moving;
  std::set<std::string> moving_hashes;
  ChunkList chunks;
  std::map<ChunkKey, ChunkList::iterator> chunk_index;
  int64_t chunk_bytes = 0, next_token = -1, access_clock = 0;
  uint64_t hits = 0, misses = 0, evictions = 0;
};

}  // namespace rb::cache

