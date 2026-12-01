#pragma once
#include "cache/http_policy.h"

#include <array>
#include <filesystem>
#include <memory>
#include <set>

namespace rb::cache {

struct Limits {
  int64_t max_disk_bytes = 8LL << 30;
  int64_t max_entry_bytes = 4LL << 30;
  int64_t l1_bytes = 128LL << 20;
};

struct Entry {
  int64_t id = 0;
  std::string url, site, mime, page_url, title;
  Kind kind = Kind::File;
  int64_t total_size = -1, stored_bytes = 0;  // Stored bytes are the union of covered byte ranges.
  bool complete = false;
  std::string sha256;
  int64_t created = 0, last_access = 0, expires_at = 0;
  bool pinned = false;
  int segments = 0;
  std::string etag, last_modified;
  Headers headers;
};

struct WriteRequest {
  std::string url, mime, page_url, title;
  Headers headers;
  Policy policy;
  int64_t range_start = 0, total_size = -1;
};

struct QueryOptions {
  enum class Sort { LastAccess, Created, Size, Site, Name };
  std::set<Kind> kinds;
  std::string search, site;
  bool complete_only = false, partial_only = false, pinned_only = false;
  Sort sort = Sort::LastAccess;
  bool ascending = false;
  int64_t limit = -1, offset = 0;
};
struct SiteSummary {
  std::string site;
  int64_t entries = 0, bytes = 0;
};
struct ClearScope {
  enum Type { All, Unpinned, Site, Kind, OlderThan };
  Type type = All;
  std::string site;
  rb::cache::Kind kind = rb::cache::Kind::File;
  int64_t seconds = 0;  // OlderThan compares last access with NowSec() - seconds.
};
struct Stats {
  int64_t disk_bytes = 0, logical_bytes = 0;
  int64_t entries = 0, complete = 0, partial = 0;
  std::array<int64_t, 5> per_kind_bytes{};  // Indexed by Kind.
  int64_t l1_bytes = 0, l1_items = 0;
  uint64_t l1_hits = 0, l1_misses = 0, evictions = 0;
};
enum class VerifyResult { Ok, NotFound, Incomplete, Corrupt, IoError };
struct MoveResult {
  enum Status { Moved, NotFound, Incomplete, Busy, IntegrityFailed, IoError };
  int64_t id = 0;
  Status status = IoError;
  std::filesystem::path dest;
  std::string message;
  std::vector<int64_t> also_removed;
};

// Thread-safe URL index. The caller checks request variants before serving Vary
// responses and IsFresh before serving without revalidation. Keep one open store
// per directory. Readers retain their file snapshot through removal or replacement.
class CacheStore {
 public:
  class Writer {
   public:
    ~Writer();
    bool Append(const void* data, size_t len);
    // The same immutable allocation is used for disk I/O and media L1.
    bool Append(std::shared_ptr<const std::string> chunk);
    bool Commit();

   private:
    friend class CacheStore;
    struct Impl;
    explicit Writer(std::unique_ptr<Impl> impl) noexcept;
    std::unique_ptr<Impl> impl_;
  };
  class Reader {
   public:
    ~Reader();
    int Read(void* buf, int len);
    int64_t remaining() const;

   private:
    friend class CacheStore;
    struct Impl;
    explicit Reader(std::unique_ptr<Impl> impl) noexcept;
    std::unique_ptr<Impl> impl_;
  };

  static std::unique_ptr<CacheStore> Open(const std::filesystem::path& dir, Limits limits,
                                          std::string* error = nullptr);
  ~CacheStore();
  std::unique_ptr<Writer> BeginWrite(const WriteRequest& request);
  std::optional<Entry> Find(const std::string& url);
  std::optional<Entry> Get(int64_t id);
  bool Covers(int64_t id, int64_t start, int64_t end_inclusive);
  std::vector<ByteRange> Coverage(int64_t id);
  // An end of -1 means through the known end of the resource.
  std::shared_ptr<Reader> OpenReader(int64_t id, int64_t start, int64_t end_inclusive);
  static bool IsFresh(const Entry& entry, int64_t now) noexcept;
  void Refresh(int64_t id, int64_t new_expires_at, const std::string& etag,
               const std::string& last_modified);

  std::vector<Entry> Query(const QueryOptions& options = {});
  std::vector<SiteSummary> Sites();
  bool Pin(int64_t id, bool pinned);
  bool Remove(const std::vector<int64_t>& ids);
  bool Clear(const ClearScope& scope);
  rb::cache::Stats Stats();
  bool EvictToFit();
  void SetLimits(Limits limits);
  void SetL1Limit(int64_t bytes);
  // Segmented entries have no whole-blob digest and return Incomplete.
  VerifyResult Verify(int64_t id);
  std::vector<MoveResult> MoveOut(const std::vector<int64_t>& ids,
                                  const std::filesystem::path& dest_dir);

 private:
  struct State;
  explicit CacheStore(std::shared_ptr<State> state) noexcept;
  std::shared_ptr<State> state_;
};

}  // namespace rb::cache

