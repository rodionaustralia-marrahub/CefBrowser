#include "cache/store_internal.h"

#include <algorithm>
#include <limits>
#include <tuple>

namespace rb::cache {
using namespace detail;

Limits detail::NormalizeLimits(Limits limits) {
  limits.max_disk_bytes = std::max<int64_t>(0, limits.max_disk_bytes);
  limits.max_entry_bytes = std::max<int64_t>(0, limits.max_entry_bytes);
  limits.l1_bytes = std::max<int64_t>(0, limits.l1_bytes);
  return limits;
}

namespace {

std::optional<int64_t> ReadEnd(const Entry& entry, int64_t start, int64_t end) {
  if (start < 0) return {};
  if (end == -1) {
    if (entry.total_size < 0 || start > entry.total_size ||
        (start == entry.total_size && start != 0)) return {};
    return entry.total_size;
  }
  if (end < start || end == (std::numeric_limits<int64_t>::max)()) return {};
  return end + 1;
}

bool RepresentationChanged(const Entry& old, const WriteRequest& request) {
  const auto differs = [](const std::string& a, const std::string& b) {
    return !a.empty() && !b.empty() && a != b;
  };
  if (old.total_size >= 0 && request.total_size >= 0 && old.total_size != request.total_size) return true;
  if (!old.etag.empty() && !request.policy.etag.empty()) return differs(old.etag, request.policy.etag);
  return differs(old.last_modified, request.policy.last_modified);
}

int64_t SaveMetadata(sqlite3* db, const WriteRequest& request, Kind kind, int64_t total,
                     int64_t now, int64_t access, const std::string& etag, const std::string& modified) {
  Statement row(db, R"sql(
    INSERT INTO entry(url,site,mime,page_url,title,kind,total_size,created,last_access,access_seq,
                      expires_at,etag,last_modified,headers)
    VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?)
    ON CONFLICT(url) DO UPDATE SET mime=excluded.mime,page_url=excluded.page_url,title=excluded.title,
      kind=excluded.kind,total_size=excluded.total_size,last_access=excluded.last_access,
      access_seq=excluded.access_seq,expires_at=excluded.expires_at,etag=excluded.etag,
      last_modified=excluded.last_modified,headers=excluded.headers
    RETURNING id
  )sql");
  row.Bind(1, request.url);
  row.Bind(2, UrlHost(request.url));
  row.Bind(3, request.mime);
  row.Bind(4, request.page_url);
  row.Bind(5, request.title);
  row.Bind(6, static_cast<int64_t>(kind));
  row.Bind(7, total);
  row.Bind(8, now);
  row.Bind(9, now);
  row.Bind(10, access);
  row.Bind(11, request.policy.expires_at);
  row.Bind(12, etag);
  row.Bind(13, modified);
  row.Bind(14, EncodeHeaders(request.headers));
  if (!row.Step()) throw std::runtime_error("Cannot save cache metadata");
  const auto id = row.Int(0);
  row.Step();
  return id;
}

}  // namespace

struct CacheStore::Writer::Impl {
  Impl(std::shared_ptr<State> state, const WriteRequest& request)
      : state(std::move(state)), request(request), kind(KindFromMime(request.mime, request.url)) {}

  void Finish() noexcept {
    file.Close();
    if (!registered) return;
    DeleteFileQuiet(temp);
    state->DropChunks(token);
    const auto it = state->writers.find(request.url);
    if (--it->second == 0) state->writers.erase(it);
    registered = false;
  }

  bool Fits(size_t len) const {
    const auto end_limit = request.total_size < 0 ? state->limits.max_entry_bytes :
                           std::min(request.total_size, state->limits.max_entry_bytes);
    const auto end = request.range_start + bytes;
    return end <= end_limit && len <= static_cast<uint64_t>(end_limit - end);
  }

  bool Append(const void* data, size_t len, std::shared_ptr<const std::string> chunk) {
    std::lock_guard writer_guard(mutex);
    bool retain = false;
    {
      std::lock_guard guard(state->mutex);
      if (!registered) return false;
      if ((!data && len != 0) || !Fits(len)) { Finish(); return false; }
      if (len == 0) return true;
      retain = (kind == Kind::Video || kind == Kind::Audio) &&
               len <= static_cast<uint64_t>(state->limits.l1_bytes);
    }
    if (retain && !chunk) {
      try { chunk = std::make_shared<const std::string>(static_cast<const char*>(data), len); }
      catch (...) { /* Use the caller's buffer if there is no memory for L1. */ }
    }
    if (chunk) data = chunk->data();
    if (!Write(file, data, len)) {
      std::lock_guard guard(state->mutex);
      Finish();
      return false;
    }
    const auto* cursor = static_cast<const char*>(data);
    for (size_t left = len; left > 0;) {
      const auto count = std::min<size_t>(left, 1 << 20);
      hash.Update(cursor, count);
      cursor += count;
      left -= count;
    }
    if (retain && chunk) {
      std::lock_guard guard(state->mutex);
      try { state->PutChunk(token, request.range_start + bytes, std::move(chunk)); }
      catch (...) { /* Disk remains authoritative when L1 allocation fails. */ }
    }
    bytes += static_cast<int64_t>(len);
    return true;
  }

  bool Save(const std::string& digest);

  std::shared_ptr<State> state;
  WriteRequest request;
  Kind kind;
  Sha256 hash;
  std::mutex mutex;
  File file;
  fs::path temp;
  int64_t token = 0, bytes = 0;
  bool registered = false;
};

bool CacheStore::Writer::Impl::Save(const std::string& digest) {
  const auto old = state->Lookup("url", 0, request.url);
  if ((old && state->moving.contains(old->id)) ||
      (!digest.empty() && state->moving_hashes.contains(digest))) return false;
  const bool full = !digest.empty();
  const bool compatible = old && !RepresentationChanged(*old, request);
  const int64_t total = full ? bytes : request.total_size >= 0 ? request.total_size :
                        compatible ? old->total_size : -1;
  // Unknown-total segments may extend a previously unknown representation only.
  if (total >= 0 && request.range_start + bytes > total) return false;

  std::string etag = request.policy.etag;
  std::string modified = request.policy.last_modified;
  if (!full && compatible) {
    if (etag.empty()) etag = old->etag;
    if (modified.empty()) modified = old->last_modified;
  }

  RemovedFiles removed;
  fs::path destination;
  bool installed = false;
  const bool replaces_parts = full || !compatible || !old->sha256.empty();
  int64_t id = 0;
  try {
    Transaction transaction(state->db);
    id = SaveMetadata(state->db, request, kind, total, NowSec(), state->Touch(), etag, modified);
    if (replaces_parts) state->DropSegments(id, removed);


    int64_t stored = bytes, segment_count = 0;
    bool complete = full;
    if (full) {
      destination = state->Blob(digest);
      Statement blob(state->db, "INSERT OR IGNORE INTO blob(sha256,bytes) VALUES(?,?)");
      blob.Bind(1, digest);
      blob.Bind(2, bytes);
      blob.Step();
    } else {
      // Replace exact duplicates while keeping differently bounded overlaps.
      Statement duplicate(state->db, "SELECT id FROM segment WHERE entry_id=? AND start=? AND end=?");
      duplicate.Bind(1, id);
      duplicate.Bind(2, request.range_start);
      duplicate.Bind(3, request.range_start + bytes);
      std::vector<int64_t> duplicates;
      while (duplicate.Step()) duplicates.push_back(duplicate.Int(0));
      for (const auto old_id : duplicates) {
        removed.paths.push_back(state->Segment(id, old_id));
        Statement deletion(state->db, "DELETE FROM segment WHERE id=?");
        deletion.Bind(1, old_id);
        deletion.Step();
      }
      Statement segment(state->db, "INSERT INTO segment(entry_id,start,end) VALUES(?,?,?)");
      segment.Bind(1, id);
      segment.Bind(2, request.range_start);
      segment.Bind(3, request.range_start + bytes);
      segment.Step();
      destination = state->Segment(id, sqlite3_last_insert_rowid(state->db));
      Entry segmented;
      segmented.id = id;
      const auto parts = state->Parts(segmented);
      const auto coverage = MergeCoverage(parts);
      if (total >= 0 && !coverage.empty() && coverage.back().end >= total)
        throw std::runtime_error("Segment coverage exceeds representation size");
      stored = 0;
      for (const auto& range : coverage) stored += range.end - range.start + 1;
      complete = total > 0 && coverage.size() == 1 && coverage.front().start == 0 && stored == total;
      segment_count = static_cast<int64_t>(parts.size());
    }

    Statement update(state->db, "UPDATE entry SET sha256=?,stored_bytes=?,complete=?,segments=? WHERE id=?");
    update.Bind(1, digest);
    update.Bind(2, stored);
    update.Bind(3, complete);
    update.Bind(4, segment_count);
    update.Bind(5, id);
    update.Step();
    state->CollectBlobs(removed);

    EnsureCacheDirectory(destination.parent_path());
    if (IsReparsePoint(destination)) throw std::runtime_error("Cache file is a reparse point");
    if (!full || !fs::is_regular_file(destination)) {
      if (!MoveFileExW(temp.c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH))
        throw std::runtime_error("Cannot install cache file");
      installed = true;
    }
    transaction.Commit();
  } catch (...) {
    if (installed) DeleteFileQuiet(destination);
    throw;
  }

  state->FinishRemoval(removed);
  if (replaces_parts || !removed.paths.empty()) state->DropChunks(id);
  try { state->PublishChunks(token, id, destination); }
  catch (...) { /* The committed disk representation remains usable. */ }
  return true;
}

struct CacheStore::Reader::Impl {
  struct OpenSlice {
    Slice slice;
    File file;
  };
  std::shared_ptr<State> state;
  std::vector<OpenSlice> slices;
  std::mutex mutex;
  int64_t id = 0, offset = 0, end = 0;
  size_t current = 0;
  bool registered = false;
};

CacheStore::CacheStore(std::shared_ptr<State> state) noexcept : state_(std::move(state)) {}
CacheStore::~CacheStore() = default;
CacheStore::Writer::Writer(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}
CacheStore::Reader::Reader(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}

std::unique_ptr<CacheStore> CacheStore::Open(const fs::path& dir, Limits limits, std::string* error) try {
  if (error) error->clear();
  auto state = std::make_shared<State>();
  state->dir = fs::absolute(dir).lexically_normal();
  state->limits = NormalizeLimits(limits);
  state->Init();
  return std::unique_ptr<CacheStore>(new CacheStore(std::move(state)));
} catch (const std::exception& e) {
  if (error) { try { *error = e.what(); } catch (...) {} }
  return {};
} catch (...) { return {}; }

std::unique_ptr<CacheStore::Writer> CacheStore::BeginWrite(const WriteRequest& request) try {
  if (!request.policy.storable || request.url.empty() || request.range_start < 0 ||
      request.total_size < -1 || (request.total_size >= 0 && request.range_start > request.total_size)) return {};
  auto writer = std::unique_ptr<Writer>(new Writer(std::make_unique<Writer::Impl>(state_, request)));
  auto& impl = *writer->impl_;
  std::lock_guard guard(state_->mutex);
  if (!impl.Fits(0) || request.total_size > state_->limits.max_entry_bytes) return {};
  const auto old = state_->Lookup("url", 0, request.url);
  if (old && state_->moving.contains(old->id)) return {};
  impl.token = state_->next_token--;
  impl.temp = state_->dir / L"tmp" / std::to_wstring(-impl.token);
  auto [position, inserted] = state_->writers.try_emplace(request.url, 0);
  impl.file = File(CreateFileW(impl.temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                              FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!impl.file) {
    if (inserted) state_->writers.erase(position);
    return {};
  }
  ++position->second;
  impl.registered = true;
  return writer;
} catch (...) { return {}; }

CacheStore::Writer::~Writer() {
  if (!impl_->registered) return;
  std::lock_guard guard(impl_->state->mutex);
  impl_->Finish();
}
bool CacheStore::Writer::Append(const void* data, size_t len) try {
  return impl_->Append(data, len, {});
} catch (...) { return false; }
bool CacheStore::Writer::Append(std::shared_ptr<const std::string> chunk) try {
  if (!chunk) return false;
  const auto* data = chunk->data();
  const auto size = chunk->size();
  return impl_->Append(data, size, std::move(chunk));
} catch (...) { return false; }

bool CacheStore::Writer::Commit() try {
  std::lock_guard writer_guard(impl_->mutex);
  if (!impl_->registered) return false;
  try {
    const auto& request = impl_->request;
    const bool full = request.range_start == 0 && (request.total_size < 0 || impl_->bytes == request.total_size);
    const bool flushed = (full || impl_->bytes != 0) && FlushFileBuffers(impl_->file.get());
    impl_->file.Close();
    const auto digest = flushed && full ? impl_->hash.FinalHex() : std::string();
    std::lock_guard guard(impl_->state->mutex);
    const bool committed = flushed && impl_->Fits(0) &&
                           request.total_size <= impl_->state->limits.max_entry_bytes && impl_->Save(digest);
    impl_->Finish();
    if (committed) {
      try { impl_->state->Evict(); } catch (...) { /* The write has already committed. */ }
    }
    return committed;
  } catch (...) {
    std::lock_guard guard(impl_->state->mutex);
    impl_->Finish();
    return false;
  }
} catch (...) { return false; }

std::optional<Entry> CacheStore::Find(const std::string& url) try {
  std::lock_guard guard(state_->mutex);
  return state_->Lookup("url", 0, url);
} catch (...) { return {}; }
std::optional<Entry> CacheStore::Get(int64_t id) try {
  std::lock_guard guard(state_->mutex);
  return state_->Lookup("id", id);
} catch (...) { return {}; }
bool CacheStore::Covers(int64_t id, int64_t start, int64_t end) try {
  std::lock_guard guard(state_->mutex);
  const auto entry = state_->Lookup("id", id);
  if (!entry) return false;
  const auto stop = ReadEnd(*entry, start, end);
  return stop && ReadPlan(state_->Parts(*entry), start, *stop).has_value();
} catch (...) { return false; }
std::vector<ByteRange> CacheStore::Coverage(int64_t id) try {
  std::lock_guard guard(state_->mutex);
  const auto entry = state_->Lookup("id", id);
  return entry ? MergeCoverage(state_->Parts(*entry)) : std::vector<ByteRange>();
} catch (...) { return {}; }

std::shared_ptr<CacheStore::Reader> CacheStore::OpenReader(int64_t id, int64_t start, int64_t end) try {
  std::lock_guard guard(state_->mutex);
  const auto entry = state_->Lookup("id", id);
  if (!entry || state_->moving.contains(id)) return {};
  const auto stop = ReadEnd(*entry, start, end);
  if (!stop) return {};
  auto plan = ReadPlan(state_->Parts(*entry), start, *stop);
  if (!plan) return {};
  auto impl = std::make_unique<Reader::Impl>();
  impl->state = state_;
  impl->id = id;
  impl->offset = start;
  impl->end = *stop;
  for (auto& slice : *plan) {
    auto file = OpenRead(slice.path);
    if (!file) return {};
    impl->slices.push_back({std::move(slice), std::move(file)});
  }
  auto reader = std::shared_ptr<Reader>(new Reader(std::move(impl)));
  Statement touch(state_->db, "UPDATE entry SET last_access=?, access_seq=? WHERE id=?");
  touch.Bind(1, NowSec());
  touch.Bind(2, state_->Touch());
  touch.Bind(3, id);
  touch.Step();
  ++state_->readers[id];
  reader->impl_->registered = true;
  return reader;
} catch (...) { return {}; }

CacheStore::Reader::~Reader() {
  if (!impl_->registered) return;
  std::lock_guard guard(impl_->state->mutex);
  impl_->slices.clear();
  const auto it = impl_->state->readers.find(impl_->id);
  if (--it->second == 0) impl_->state->readers.erase(it);
}
int CacheStore::Reader::Read(void* buf, int len) try {
  std::lock_guard reader_lock(impl_->mutex);
  if (len < 0 || (!buf && len > 0)) return -1;
  if (len == 0 || impl_->offset == impl_->end) return 0;
  auto* bytes = static_cast<char*>(buf);
  int done = 0;
  while (done < len && impl_->offset < impl_->end) {
    auto& [slice, file] = impl_->slices[impl_->current];
    auto count = static_cast<DWORD>(std::min<int64_t>(len - done, slice.end - impl_->offset));
    bool cached = false;
    {
      std::lock_guard guard(impl_->state->mutex);
      cached = impl_->state->ReadChunk(impl_->id, slice.path, impl_->offset, bytes + done, count);
    }
    if (!cached && !ReadAt(file, impl_->offset - slice.file_start, bytes + done, count))
      return done > 0 ? done : -1;
    done += static_cast<int>(count);
    impl_->offset += count;
    if (impl_->offset == slice.end) ++impl_->current;
  }
  return done;
} catch (...) { return -1; }
int64_t CacheStore::Reader::remaining() const try {
  std::lock_guard guard(impl_->mutex);
  return impl_->end - impl_->offset;
} catch (...) { return 0; }

bool CacheStore::IsFresh(const Entry& entry, int64_t now) noexcept { return entry.expires_at > now; }
void CacheStore::Refresh(int64_t id, int64_t expires, const std::string& etag, const std::string& modified) try {
  std::lock_guard guard(state_->mutex);
  Statement update(state_->db, "UPDATE entry SET expires_at=?,etag=?,last_modified=? WHERE id=?");
  update.Bind(1, expires);
  update.Bind(2, etag);
  update.Bind(3, modified);
  update.Bind(4, id);
  update.Step();
} catch (...) {}

}  // namespace rb::cache

