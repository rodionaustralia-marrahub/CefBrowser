# Brief A — Unified Cache store + media helpers

Read `docs/briefs/COMMON.md` first. Your directories: `src/core/cache/`, `src/core/media/`,
tests `tests/unit/cache_*.cc`, `tests/unit/media_*.cc`. BUILD = `build\codex-a`, AREAS = `cache;media`.

## Purpose
The browser tees eligible HTTP response bodies (images, video, audio, documents, other files) into its own
two-level cache and later serves them back, lists them in an internal gallery and lets the user MOVE them out
to a normal folder. L1 = RAM (nearest media segments), L2 = NVMe files, one SQLite index for both.
The app calls this library from a dedicated worker thread plus occasional calls from other threads, so
`CacheStore` must be internally synchronised (one mutex is fine; never hold it across large file hashing if
avoidable, but correctness first).

## 1. `cache/http_policy.h` — pure functions
- `Kind { Image, Video, Audio, Document, File }` and `Kind KindFromMime(mime, url)` (mime first; fall back to
  the URL extension; documents = pdf, office formats, epub, txt, etc.; everything else File).
  `const char* KindName(Kind)`, `std::string ExtensionForMime(mime)` (".jpg", ".mp4", ".webm", ".m4a", ".pdf" …;
  empty when unknown).
- `struct Policy { bool storable; bool servable; int64_t expires_at; std::string etag; std::string last_modified; std::string reason; }`
- `Policy EvaluatePolicy(method, status, request_headers, response_headers, now_sec, private_mode)` where
  headers are `std::vector<std::pair<std::string,std::string>>` (case-insensitive names, duplicates allowed).
  Rules (a private, single-user browser cache; be conservative, RFC 9111 spirit):
  - not storable when: `private_mode`; method != GET; status not 200 or 206; `Cache-Control: no-store` on the
    request or the response; response has `Set-Cookie`; request has `Authorization` unless the response says
    `public`; `Vary: *`; `Vary` naming anything other than `Accept-Encoding`, `Origin`, `Range`.
    `reason` says which rule fired.
  - `private` IS storable (this is a private cache).
  - freshness: `max-age` (minus `Age`) > `Expires - Date` > heuristic 10% of `Date - Last-Modified` capped at
    24 h; no validator and no freshness info => `expires_at = now` (stored, but must revalidate).
    `no-cache` or `must-revalidate` with max-age=0 => `expires_at = now`. `immutable` => at least 1 year.
  - `servable` = storable (serving decisions about freshness are made by the store with `expires_at`).
- `struct ByteRange { int64_t start, end; }` (inclusive end, -1 = open). `ParseRangeHeader("bytes=a-b")`
  (single range only; suffix ranges `bytes=-n` reported as unsupported) and
  `ParseContentRange("bytes a-b/total")` → start, end, total (-1 for `*`).

## 2. `cache/cache_store.h` — the store
```
struct Limits { int64_t max_disk_bytes = 8LL<<30; int64_t max_entry_bytes = 4LL<<30; int64_t l1_bytes = 128LL<<20; };
struct Entry {  // one row per URL
  int64_t id; std::string url, site /*host*/, mime, page_url /*document that requested it*/, title;
  Kind kind; int64_t total_size /* -1 unknown */, stored_bytes; bool complete;
  std::string sha256 /* complete single-blob entries only */;
  int64_t created, last_access, expires_at; bool pinned; int segments /* 0 for whole blobs */;
  std::string etag, last_modified;
  std::vector<std::pair<std::string,std::string>> headers; // response headers to replay (content-type, CORS…)
};
```
`static std::unique_ptr<CacheStore> Open(dir, limits, std::string* error)` — creates `dir/index.sqlite`
(WAL), `dir/blobs/xx/<sha256>`, `dir/segments/<entry id>/…`, `dir/tmp/`. On open: empty `tmp/`, drop index
rows whose files are missing, delete files nobody references.

Writing (streaming, called as bytes arrive from the network):
- `std::unique_ptr<Writer> BeginWrite(const WriteRequest&)` with url, mime, page_url, title, headers, Policy,
  `range_start` (0 for a full 200 response; the Content-Range start for a 206), `total_size` (-1 unknown).
  Returns null when not storable or when the entry would exceed `max_entry_bytes`.
- `Writer::Append(data, len)`; `Writer::Commit()`; destructor without Commit = abort (temp file removed, index
  untouched). A writer that exceeds `max_entry_bytes` while appending aborts itself and Commit returns false.
- Full responses (range_start == 0 and, at commit, either total unknown or bytes written == total): content
  addressed. Hash while writing; at commit rename the temp file to `blobs/xx/<sha256>`; if that blob already
  exists, delete the temp file and just add a reference (DEDUPLICATION: N URLs → 1 file, refcount in a `blob`
  table). Replacing the content of an existing URL releases the old blob reference.
- Anything else is a media SEGMENT of that URL: stored as its own file with (entry, start, end). Overlapping or
  adjacent segments of one entry are allowed; coverage is computed over the union. When the union covers
  `[0,total)` the entry becomes `complete` (still stored as segments; do not rewrite data).
  A full 200 response that ends early (fewer bytes than Content-Length) is stored as a segment `[0,n)`.
- Bytes written by a Writer for Video/Audio kinds also go to L1: keep the appended chunks as
  `std::shared_ptr<const std::string>` shared between L1 and nothing else — no second copy of the data may be
  made for L1 (the disk write uses the same buffer). L1 is a byte-bounded LRU (`limits.l1_bytes`) keyed by
  (entry id, offset). Reads consult L1 first, then disk. `SetL1Limit(bytes)` shrinks/evicts immediately.

Reading:
- `std::optional<Entry> Find(url)`, `std::optional<Entry> Get(id)`.
- `bool Covers(id, start, end_inclusive)`; `std::vector<ByteRange> Coverage(id)` (merged, sorted).
- `std::shared_ptr<Reader> OpenReader(id, start, end_inclusive)` → null unless fully covered.
  `int Reader::Read(void* buf, int len)` (0 = end, -1 = error), `int64_t Reader::remaining()`. While any Reader
  for an entry is alive the entry counts as "actively referenced". Opening a reader updates `last_access`.
  Readers must stay valid if the entry is evicted meanwhile (keep handles open; Windows: open files with
  FILE_SHARE_DELETE | FILE_SHARE_READ so deletion/rename is not blocked) — add a test for this.
- `bool IsFresh(const Entry&, now)`; `void Refresh(id, new_expires_at, etag, last_modified)` (after a 304).

Management:
- `std::vector<Entry> Query(const QueryOptions&)`: kinds filter (set), `search` (substring over url, title,
  site, mime; case-insensitive), `site`, `complete_only` / `partial_only`, `pinned_only`, sort by
  {last_access, created, size, site, name} asc/desc, limit/offset. `std::vector<SiteSummary> Sites()`
  (site, entry count, bytes) for grouping.
- `Pin(id, bool)`, `Remove(ids)`, `Clear(ClearScope{All, Unpinned, Site(site), Kind(k), OlderThan(sec)})`.
- `Stats Stats()` → disk bytes (unique blob bytes + segment bytes), logical bytes (sum over entries, shows
  the dedup saving), entries, complete/partial counts, per-kind bytes, l1 bytes/items/hits/misses, evictions.
- LRU + TTL eviction, run automatically after each Commit and via `EvictToFit()`: first expired unpinned
  entries with no validator, then least-recently-accessed unpinned entries, until disk bytes ≤ max_disk_bytes.
  Pinned and actively-referenced entries are never evicted. `SetLimits(limits)`.
- `VerifyResult Verify(id)`: re-hash a complete blob entry and compare with the index; on mismatch remove the
  entry and report `Corrupt`.

MOVE out of the cache (the gallery's main operation — MOVE, not copy, no re-download):
`std::vector<MoveResult> MoveOut(const std::vector<int64_t>& ids, const std::filesystem::path& dest_dir)`
with `MoveResult { id; Status{Moved, NotFound, Incomplete, Busy, IntegrityFailed, IoError}; dest path; message; }`.
Per entry, in this order:
1. unknown id → NotFound; not `complete` → Incomplete; actively referenced (live Reader/Writer) → Busy.
2. target name: `Content-Disposition` filename (plain `filename=` and RFC 5987 `filename*=UTF-8''…`) →
   last URL path segment (percent-decoded) → `<site>-<id>`; pass through `rb::SanitizeFileName`; append
   `ExtensionForMime` when the name has no extension. NAME CONFLICTS: never overwrite — `name.ext`,
   `name (2).ext`, `name (3).ext`, …; also unique within the same batch.
3. verify integrity BEFORE the cache copy is given up: re-hash the blob and compare with the indexed sha256
   (mismatch → IntegrityFailed, entry removed as corrupt, nothing written to dest).
4. whole blob on the same volume: `MoveFileExW` rename (no data copy). Different volume, or the rename fails
   with ERROR_NOT_SAME_DEVICE: copy to `dest/.<name>.rbpart`, flush, re-hash the copy, compare, rename to the
   final name, and only then delete the cache blob. Segmented complete entry: concatenate segments in order
   into the `.rbpart` file, check the size equals `total_size`, rename.
5. only after the destination file is final: remove the index rows. Because of deduplication a blob may be
   referenced by several URLs — moving it removes every entry that references that blob (report them in
   `MoveResult::also_removed`).
6. ANY error in 2–5 → status IoError/IntegrityFailed, partial destination file deleted, cache entry and blob
   left exactly as they were.

## 3. `media/hls.h`
`ParseM3u8(text, base_url)` → `Playlist { bool valid, is_master, endlist; double target_duration;
std::vector<Variant{url, bandwidth, width, height, codecs}>; std::vector<Segment{url, duration, ByteRange
(optional), sequence}>; std::string init_segment_url (EXT-X-MAP); std::string key_method; double total_duration; }`.
Resolve relative URIs against `base_url` (absolute, scheme-relative, root-relative, path-relative, `..`).
`key_method` = METHOD of EXT-X-KEY ("NONE", "AES-128", "SAMPLE-AES", …) — the caller refuses to prefetch
anything except NONE and AES-128 (never touch DRM), so report it faithfully.

## 4. `media/buffer_policy.h` — pure decision function for the buffering modes
```
enum class Mode { Economy, Balanced, Extended, FullVideo, Adaptive };
struct NetMetrics { double throughput_kbps; double rtt_ms; double loss_pct; int parallel_requests; bool metered_or_proxy; };
struct SysMetrics { int64_t free_ram_bytes, free_commit_bytes, free_disk_bytes, cache_free_bytes; };
struct MediaInfo  { double bitrate_kbps /*0 unknown*/; double duration_sec /*0 unknown*/; int64_t total_bytes /*-1*/; double position_sec; };
struct Budget { bool prefetch; double ahead_seconds; int64_t ahead_bytes; int parallel; int64_t l1_bytes;
                int mse_video_mb, mse_audio_mb; bool whole_asset; std::string reason; };
Budget ComputeBudget(Mode, const NetMetrics&, const SysMetrics&, const MediaInfo&);
```
Intent: Economy = no prefetch, 32 MB L1, Chromium default MSE limits (150/12). Balanced ≈ 60 s ahead, 64 MB L1.
Extended ≈ 10 min ahead, 256 MB L1, MSE 512/64. FullVideo = whole asset (bounded by cache free space and
disk free space minus a 2 GB reserve), 256 MB L1, MSE 1024/128. Adaptive: choose ahead time from the ratio
throughput/bitrate (slower-than-realtime or lossy/high-RTT links buffer MORE while it can still help; fast
stable links buffer moderately), reduce `parallel` when `parallel_requests` is high or loss > 2%, shrink L1 and
MSE limits when free RAM < 2 GB or free commit < 4 GB (never below Economy), cap bytes by cache/disk space,
and never set `whole_asset` unless it fits. Every clamp that fires is named in `reason`. All budgets must be
monotone and bounded: no negative numbers, parallel in [1,6], l1 ≥ 16 MB.

## Tests you must write (minimum)
policy table tests (each rule above); range/content-range parsing; write+read round trip; dedup (two URLs,
one blob, disk bytes counted once, removing one keeps the other); segments + coverage + completion; early-
terminated 200; L1 hit/miss counters and L1 eviction with no data copy (check `use_count`/pointer identity);
TTL + LRU eviction order, pinned and actively-read entries survive; reopen store (persistence + orphan
cleanup); Verify detects a corrupted blob; MoveOut: same volume, name conflicts (existing file and in-batch),
Content-Disposition names, Busy while a Reader is open, Incomplete, corrupted blob → IntegrityFailed with
nothing in dest, dedup group removal, segmented complete entry concatenation, failure injection (make dest a
path that cannot be created) leaves the cache intact; cross-volume move when the environment variable
`RB_TEST_OTHER_VOLUME` names a directory on another drive (skip, printing "SKIPPED", when unset);
HLS: master, VOD media playlist with byte ranges and EXT-X-MAP, relative URL forms, key methods;
buffer policy: each mode, low-RAM clamp, low-disk clamp, lossy link, whole-asset fit/no-fit.
