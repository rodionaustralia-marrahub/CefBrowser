#include "cache_engine.h"

#include <algorithm>
#include <deque>

#include "common/util.h"
#include "include/cef_urlrequest.h"
#include "ipc.h"
#include "media/hls.h"
#include "mem/metrics.h"
#include "mem_manager.h"
#include "store/settings.h"

namespace rbapp {

using rb::cache::ByteRange;
using rb::cache::CacheStore;
using rb::cache::Entry;
using rb::cache::Headers;
using rb::cache::Kind;

namespace {

const int64_t kMediaBufferTtlSec = 6 * 3600;   // media-buffer lifetime when the server gave no freshness
const int64_t kChunk = 4LL << 20;              // prefetch range size
const int64_t kPlayerLead = 1LL << 20;         // bytes assumed in flight on the player's own connection
const int64_t kRollBytes = 2LL << 20;          // a streaming media transfer is committed to the store in pieces of this size
const size_t kManifestMax = 2u << 20;

// Verbose cache decisions in browser.log when RB_CACHE_TRACE=1 (diagnostics, off by default).
bool Tracing() {
  static const bool on = [] { char b[4]; return GetEnvironmentVariableA("RB_CACHE_TRACE", b, sizeof b) > 0; }();
  return on;
}
void Trace(const std::string& msg) {
  if (Tracing()) rb::Log("cache", msg);
}

Headers ToHeaders(const CefRequest::HeaderMap& m) {
  Headers h;
  for (auto& kv : m) h.emplace_back(kv.first.ToString(), kv.second.ToString());
  return h;
}

std::string Header(const Headers& h, std::string_view name) {
  for (auto& kv : h)
    if (rb::IEquals(kv.first, name)) return kv.second;
  return {};
}

bool HasToken(const std::string& value, std::string_view token) {
  for (auto& part : rb::Split(rb::ToLower(value), ','))
    if (rb::Trim(part).rfind(token, 0) == 0) return true;
  return false;
}

bool IsManifest(const std::string& mime, const std::string& url) {
  std::string m = rb::ToLower(mime);
  if (m.find("mpegurl") != std::string::npos) return true;
  std::string path = url.substr(0, url.find_first_of("?#"));
  return rb::EndsWith(rb::ToLower(path), ".m3u8");
}

bool IsArchiveMime(const std::string& mime) {
  static const char* k[] = {"application/zip", "application/x-7z-compressed", "application/vnd.rar", "application/x-rar-compressed",
                            "application/gzip", "application/x-tar", "application/x-bzip2", "application/epub+zip"};
  std::string m = rb::ToLower(mime);
  for (auto* x : k) if (m == x) return true;
  return false;
}

// Decides whether a response may enter the store and fills the write request.
bool MakeWrite(const std::string& url, int status, const Headers& reqh, const Headers& resph, const std::string& mime,
               const TabNetInfo& info, rb::cache::WriteRequest* wr, Kind* kind) {
  if (status != 200 && status != 206) return false;
  *kind = rb::cache::KindFromMime(mime, url);
  std::string enc = rb::ToLower(Header(resph, "Content-Encoding"));
  if (!enc.empty() && enc != "identity") return false;  // only byte-exact bodies are stored
  if (rb::StartsWith(rb::ToLower(Header(resph, "Content-Disposition")), "attachment")) return false;  // that is a download
  if (*kind == Kind::File && !IsArchiveMime(mime)) return false;
  // Pages, scripts and styles stay in Chromium's HTTP cache; this store is for media and files.
  std::string lm = rb::ToLower(mime);
  if (*kind == Kind::Document && (rb::StartsWith(lm, "text/") || lm.find("html") != std::string::npos || lm.find("xml") != std::string::npos ||
                                  lm.find("json") != std::string::npos || lm.find("javascript") != std::string::npos))
    return false;
  int64_t now = rb::NowSec();
  rb::cache::Policy p = rb::cache::EvaluatePolicy("GET", status, reqh, resph, now, false);
  if (!p.storable) return false;
  bool media = *kind == Kind::Video || *kind == Kind::Audio;
  // Media buffer != HTTP cache: segments without freshness info stay usable for the playback
  // session, unless the server explicitly demands revalidation.
  std::string cc = Header(resph, "Cache-Control");
  if (media && p.expires_at <= now && !HasToken(cc, "no-cache") && !HasToken(cc, "must-revalidate")) p.expires_at = now + kMediaBufferTtlSec;
  wr->url = url;
  wr->mime = mime;
  wr->page_url = info.page_url;
  wr->title = info.title;
  wr->policy = p;
  wr->range_start = 0;
  wr->total_size = -1;
  if (status == 206) {
    auto cr = rb::cache::ParseContentRange(Header(resph, "Content-Range"));
    if (!cr) return false;
    wr->range_start = cr->start;
    wr->total_size = cr->total;
  } else {
    std::string cl = Header(resph, "Content-Length");
    if (!cl.empty()) wr->total_size = _atoi64(cl.c_str());
  }
  static const char* keep[] = {"content-type", "content-disposition", "access-control-allow-origin", "access-control-allow-credentials",
                               "access-control-expose-headers", "timing-allow-origin", "cross-origin-resource-policy", "cache-control",
                               "etag", "last-modified", "expires", "x-content-type-options", "content-language"};
  wr->headers.clear();
  for (auto& kv : resph)
    for (auto* k : keep)
      if (rb::IEquals(kv.first, k)) wr->headers.push_back(kv);
  return true;
}

// Receives body bytes on the cache thread, in order.
struct TeeSink {
  rb::cache::WriteRequest wr;
  Kind kind = Kind::File;
  bool media = false;
  bool is_manifest = false;
  std::string manifest;
  std::unique_ptr<CacheStore::Writer> writer;
  bool started = false, failed = false;
  bool rolling = false;     // long-lived media stream: commit segment by segment so the index sees progress
  int64_t bytes = 0, seg_bytes = 0;

  void Append(CacheStore* store, std::shared_ptr<const std::string> chunk) {
    bytes += static_cast<int64_t>(chunk->size());
    if (is_manifest) {
      if (manifest.size() + chunk->size() <= kManifestMax) manifest += *chunk;
      return;
    }
    if (failed) return;
    if (!started) {
      started = true;
      writer = store->BeginWrite(wr);
      if (!writer) {
        failed = true;
        return;
      }
    }
    size_t n = chunk->size();
    if (!writer->Append(std::move(chunk))) {  // the same buffer feeds L1 and the disk write
      failed = true;
      return;
    }
    seg_bytes += static_cast<int64_t>(n);
    // A player may keep one connection open for minutes and read it slowly. Without this the bytes it
    // already received would stay invisible to lookups and to the prefetcher until the transfer ends.
    if (rolling && seg_bytes >= kRollBytes) {
      if (!writer->Commit()) {
        failed = true;
        writer.reset();
        return;
      }
      wr.range_start += seg_bytes;
      seg_bytes = 0;
      writer = store->BeginWrite(wr);
      if (!writer) failed = true;
    }
  }
  // |complete| = the transfer finished normally. A cancelled media transfer still leaves a valid segment.
  bool Finish(bool complete) {
    if (!writer || failed) {
      writer.reset();
      return false;
    }
    bool ok = (complete || media) && bytes > 0 && (seg_bytes == 0 ? rolling : writer->Commit());
    writer.reset();
    return ok;
  }
};

class TeeFilter : public CefResponseFilter {
 public:
  TeeFilter(CacheEngine* e, std::shared_ptr<TeeSink> s, std::shared_ptr<std::atomic<int64_t>> progress)
      : engine_(e), sink_(std::move(s)), progress_(std::move(progress)) {}
  bool InitFilter() override { return true; }
  FilterStatus Filter(void* in, size_t in_size, size_t& in_read, void* out, size_t out_size, size_t& out_written) override {
    size_t n = std::min(in_size, out_size);
    in_read = out_written = n;
    if (n) {
      memcpy(out, in, n);
      auto chunk = std::make_shared<const std::string>(static_cast<const char*>(in), n);
      if (progress_) progress_->fetch_add(static_cast<int64_t>(n));
      auto sink = sink_;
      CacheEngine* e = engine_;
      e->PostCache([e, sink, chunk] { sink->Append(e->store(), chunk); });
    }
    return RESPONSE_FILTER_DONE;
  }

 private:
  CacheEngine* engine_;
  std::shared_ptr<TeeSink> sink_;
  std::shared_ptr<std::atomic<int64_t>> progress_;
  IMPLEMENT_REFCOUNTING(TeeFilter);
};

// Serves a cache entry to the renderer. For a Range request CEF calls Skip() to the first byte
// itself but leaves status and Content-Range to the handler (measured with CEF 158), so the
// handler answers 206 with the range it was created for. All file I/O happens on the cache thread.
class CacheServeHandler : public CefResourceHandler {
 public:
  // |first_byte| < 0 means "no Range header": the whole resource with status 200.
  CacheServeHandler(CacheEngine* e, Entry entry, int64_t first_byte, int64_t last_byte, int64_t total, bool gallery)
      : engine_(e), entry_(std::move(entry)), first_(first_byte), end_(last_byte), total_(total), gallery_(gallery) {}

  bool Open(CefRefPtr<CefRequest>, bool& handle_request, CefRefPtr<CefCallback>) override {
    handle_request = true;
    return true;
  }
  void GetResponseHeaders(CefRefPtr<CefResponse> response, int64_t& length, CefString&) override {
    CefResponse::HeaderMap h;
    for (auto& kv : entry_.headers) {
      if (rb::IEquals(kv.first, "content-type")) continue;
      if (gallery_ && rb::StartsWith(rb::ToLower(kv.first), "access-control")) continue;
      h.insert({kv.first, kv.second});
    }
    h.insert({"Accept-Ranges", "bytes"});
    h.insert({"X-RB-Cache", "hit"});
    if (first_ >= 0) h.insert({"Content-Range", "bytes " + std::to_string(first_) + "-" + std::to_string(end_) + "/" + std::to_string(total_)});
    response->SetStatus(first_ >= 0 ? 206 : 200);
    response->SetStatusText(first_ >= 0 ? "Partial Content" : "OK");
    response->SetMimeType(entry_.mime.empty() ? "application/octet-stream" : entry_.mime.substr(0, entry_.mime.find(';')));
    response->SetHeaderMap(h);
    length = first_ >= 0 ? end_ - first_ + 1 : total_;
    ++engine_->hits;
  }
  bool Skip(int64_t bytes_to_skip, int64_t& bytes_skipped, CefRefPtr<CefResourceSkipCallback>) override {
    if (reader_ || bytes_to_skip < 0 || offset_ + bytes_to_skip > total_) {
      bytes_skipped = -2;  // ERR_FAILED
      return false;
    }
    offset_ += bytes_to_skip;
    bytes_skipped = bytes_to_skip;
    return true;
  }
  bool Read(void* out, int to_read, int& read, CefRefPtr<CefResourceReadCallback> callback) override {
    read = 0;
    if (failed_ || offset_ > end_) return false;
    CefRefPtr<CacheServeHandler> self(this);
    engine_->PostCache([self, out, to_read, callback] {
      if (!self->reader_) {
        self->reader_ = self->engine_->store()->OpenReader(self->entry_.id, self->offset_, self->end_);
        if (!self->reader_) {  // evicted between lookup and read
          self->failed_ = true;
          Trace("serve failed: range no longer available, id=" + std::to_string(self->entry_.id));
          return callback->Continue(-2);
        }
      }
      int n = self->reader_->Read(out, to_read);
      if (n > 0) {
        self->offset_ += n;
        self->engine_->hit_bytes += n;
      }
      callback->Continue(n >= 0 ? n : -2);
    });
    return true;
  }
  void Cancel() override {
    CefRefPtr<CacheServeHandler> self(this);
    engine_->PostCache([self] { self->reader_.reset(); });
  }

 private:
  CacheEngine* engine_;
  Entry entry_;
  int64_t offset_ = 0, first_, end_, total_;
  bool gallery_, failed_ = false;
  std::shared_ptr<CacheStore::Reader> reader_;
  IMPLEMENT_REFCOUNTING(CacheServeHandler);
};
// ---------------------------------------------------------------------------------------
// Prefetcher: IO thread only.
class Prefetcher;
Prefetcher* g_prefetcher = nullptr;

struct Job {
  int id = 0;
  bool hls = false;
  std::string url, referer, mime, note;
  bool priv = false;
  int64_t tab_id = 0;
  int64_t total = -1, player_pos = 0;
  std::vector<rb::media::Segment> segs;
  std::string init_url;
  size_t seg_pos = 0;
  double duration = 0;
  std::set<int64_t> inflight;  // range starts (progressive) or segment indexes (hls; -1 = init segment)
  std::set<int64_t> done_segs;
  int active = 0, errors = 0;
  bool done = false, unsupported = false;
  int64_t fetched = 0, last_touch_ms = 0;
  rb::media::Budget budget;
};

class PrefetchClient;

class Prefetcher {
 public:
  explicit Prefetcher(CacheEngine* e) : engine_(e) {}

  // The player's own (network) transfer for |url|: its bytes must not be fetched twice.
  struct Live { int64_t start = 0; std::shared_ptr<std::atomic<int64_t>> written; int count = 0; };

  void OnProgressive(const std::string& url, const TabNetInfo& info, int64_t total, int64_t range_start, const std::string& mime) {
    if (!engine_->prefetch_enabled() || total < (1 << 20) || info.priv) return;
    Job* j = Find(url);
    if (!j) {
      if (jobs_.size() >= 6) Retire();
      jobs_.push_back(std::make_unique<Job>());
      j = jobs_.back().get();
      j->id = next_id_++;
      j->url = url;
      j->referer = info.page_url;
      j->tab_id = info.tab_id;
      j->total = total;
      j->mime = mime;
      rb::Log("media", "progressive job " + std::to_string(j->id) + " " + rb::UrlHost(url) + " total=" + std::to_string(total));
    }
    j->player_pos = range_start;
    j->last_touch_ms = rb::NowMs();
    Schedule(j);
    EnsureTimer();
  }

  void OnManifest(const std::string& url, const std::string& text, const TabNetInfo& info) {
    if (!engine_->prefetch_enabled() || info.priv) return;
    rb::media::Playlist p = rb::media::ParseM3u8(text, url);
    if (!p.valid || p.is_master || !p.endlist || p.segments.empty()) return;  // only VOD media playlists
    if (p.key_method != "NONE" && p.key_method != "AES-128") {
      rb::Log("media", "HLS playlist skipped: protected content (" + p.key_method + ")");
      return;  // never touch DRM-protected streams
    }
    Job* j = Find(url);
    if (!j) {
      if (jobs_.size() >= 6) Retire();
      jobs_.push_back(std::make_unique<Job>());
      j = jobs_.back().get();
      j->id = next_id_++;
      j->url = url;
      j->hls = true;
      rb::Log("media", "HLS job " + std::to_string(j->id) + " " + rb::UrlHost(url) + " segments=" + std::to_string(p.segments.size()));
    }
    j->referer = info.page_url;
    j->tab_id = info.tab_id;
    j->segs = p.segments;
    j->init_url = p.init_segment_url;
    j->duration = p.total_duration;
    j->last_touch_ms = rb::NowMs();
    Schedule(j);
    EnsureTimer();
  }

  // Player asked for |url| (possibly a range): move the playhead of the owning job.
  void OnPlayerRequest(const std::string& url, int64_t range_start) {
    for (auto& up : jobs_) {
      Job* j = up.get();
      if (!j->hls) {
        if (j->url != url) continue;
        j->player_pos = std::max<int64_t>(0, range_start);
        j->last_touch_ms = rb::NowMs();
        Schedule(j);
        return;
      }
      for (size_t i = 0; i < j->segs.size(); ++i) {
        if (j->segs[i].url != url) continue;
        if (j->segs[i].byte_range && range_start >= 0 && j->segs[i].byte_range->start != range_start) continue;
        j->seg_pos = i;
        j->last_touch_ms = rb::NowMs();
        Schedule(j);
        return;
      }
    }
  }

  void LiveBegin(const std::string& url, int64_t start, std::shared_ptr<std::atomic<int64_t>> written) {
    Live& l = live_[url];
    l.start = start;
    l.written = std::move(written);
    ++l.count;
  }
  void LiveEnd(const std::string& url) {
    auto it = live_.find(url);
    if (it != live_.end() && --it->second.count <= 0) live_.erase(it);
  }

  void OnUnitDone(int job_id, int64_t key, bool ok, int64_t bytes, bool unsupported);
  json Status();
  void Shutdown();

 private:
  Job* Find(const std::string& url) {
    for (auto& j : jobs_) if (j->url == url) return j.get();
    return nullptr;
  }
  void Retire() {
    // drop the job that was touched longest ago and has nothing in flight
    auto it = std::min_element(jobs_.begin(), jobs_.end(), [](auto& a, auto& b) { return a->last_touch_ms < b->last_touch_ms; });
    if (it != jobs_.end() && (*it)->active == 0) jobs_.erase(it);
  }
  void EnsureTimer() {
    if (timer_) return;
    timer_ = true;
    CefPostDelayedTask(TID_IO, new FnTask([this] {
      timer_ = false;
      if (g_prefetcher != this) return;
      int64_t now = rb::NowMs();
      for (auto it = jobs_.begin(); it != jobs_.end();) {
        Job* j = it->get();
        bool orphan = !engine_->TabAlive(j->tab_id) && !j->budget.whole_asset;
        if (j->active == 0 && (orphan || now - j->last_touch_ms > 15 * 60 * 1000)) it = jobs_.erase(it);
        else { Schedule(j); ++it; }
      }
      if (!jobs_.empty()) EnsureTimer();
    }), 2000);
  }
  void Schedule(Job* j);
  bool Launch(Job* j, int64_t key, const std::string& url, int64_t start, int64_t end);

  CacheEngine* engine_;
  std::vector<std::unique_ptr<Job>> jobs_;
  std::map<std::string, Live> live_;
  std::set<CefRefPtr<CefURLRequest>> requests_;
  int next_id_ = 1;
  bool timer_ = false;
  friend class PrefetchClient;
};

class PrefetchClient : public CefURLRequestClient {
 public:
  PrefetchClient(CacheEngine* e, int job, int64_t key, TabNetInfo info, Headers reqh, bool expect_range)
      : engine_(e), job_(job), key_(key), info_(std::move(info)), reqh_(std::move(reqh)), expect_range_(expect_range), start_ms_(rb::NowMs()) {}

  void OnDownloadData(CefRefPtr<CefURLRequest> request, const void* data, size_t len) override {
    if (rejected_) return;
    if (!sink_) {
      CefRefPtr<CefResponse> resp = request->GetResponse();
      int status = resp ? resp->GetStatus() : 0;
      CefResponse::HeaderMap hm;
      if (resp) resp->GetHeaderMap(hm);
      Headers resph = ToHeaders(hm);
      auto sink = std::make_shared<TeeSink>();
      // A server that ignores Range would send the whole file for every chunk: stop the job instead.
      if ((expect_range_ && status != 206) ||
          !MakeWrite(request->GetRequest()->GetURL().ToString(), status, reqh_, resph, resp ? resp->GetMimeType().ToString() : "", info_,
                     &sink->wr, &sink->kind)) {
        rejected_ = true;
        unsupported_ = expect_range_ && status == 200;
        request->Cancel();
        return;
      }
      sink->media = sink->kind == Kind::Video || sink->kind == Kind::Audio;
      ttfb_ms_ = rb::NowMs() - start_ms_;
      sink_ = sink;
    }
    bytes_ += static_cast<int64_t>(len);
    auto chunk = std::make_shared<const std::string>(static_cast<const char*>(data), len);
    auto sink = sink_;
    CacheEngine* e = engine_;
    e->PostCache([e, sink, chunk] { sink->Append(e->store(), chunk); });
  }
  void OnRequestComplete(CefRefPtr<CefURLRequest> request) override {
    bool ok = !rejected_ && request->GetRequestStatus() == UR_SUCCESS && sink_ != nullptr;
    if (ok) engine_->meter().AddRequest(static_cast<size_t>(bytes_), static_cast<double>(rb::NowMs() - start_ms_), static_cast<double>(ttfb_ms_));
    auto sink = sink_;
    CacheEngine* e = engine_;
    int job = job_;
    int64_t key = key_, bytes = bytes_;
    bool unsupported = unsupported_;
    CefRefPtr<CefURLRequest> keep = request;
    e->PostCache([=] {
      bool stored = sink && sink->Finish(ok);
      if (stored) {
        e->prefetched_bytes += bytes;
        e->NoteStored();
      }
      PostIO([=] {
        if (g_prefetcher) {
          g_prefetcher->requests_.erase(keep);
          g_prefetcher->OnUnitDone(job, key, stored, bytes, unsupported);
        }
      });
    });
  }
  void OnUploadProgress(CefRefPtr<CefURLRequest>, int64_t, int64_t) override {}
  void OnDownloadProgress(CefRefPtr<CefURLRequest>, int64_t, int64_t) override {}
  bool GetAuthCredentials(bool, const CefString&, int, const CefString&, const CefString&, CefRefPtr<CefAuthCallback>) override { return false; }

 private:
  CacheEngine* engine_;
  int job_;
  int64_t key_;
  TabNetInfo info_;
  Headers reqh_;
  bool expect_range_;
  int64_t start_ms_, ttfb_ms_ = 0, bytes_ = 0;
  bool rejected_ = false, unsupported_ = false;
  std::shared_ptr<TeeSink> sink_;
  IMPLEMENT_REFCOUNTING(PrefetchClient);
};

bool Prefetcher::Launch(Job* j, int64_t key, const std::string& url, int64_t start, int64_t end) {
  CefRefPtr<CefRequest> req = CefRequest::Create();
  req->SetURL(url);
  req->SetMethod("GET");
  Headers reqh;
  CefRequest::HeaderMap hm;
  if (start >= 0) {
    std::string r = "bytes=" + std::to_string(start) + "-" + std::to_string(end);
    hm.insert({"Range", r});
    reqh.emplace_back("Range", r);
  }
  req->SetHeaderMap(hm);
  if (!j->referer.empty() && rb::StartsWith(j->referer, "http")) req->SetReferrer(j->referer, REFERRER_POLICY_DEFAULT);
  // The engine is the only cache for these bytes: keep them out of Chromium's HTTP cache (no duplicate copy).
  req->SetFlags(UR_FLAG_DISABLE_CACHE | UR_FLAG_ALLOW_STORED_CREDENTIALS);
  TabNetInfo info;
  info.tab_id = j->tab_id;
  info.page_url = j->referer;
  CefRefPtr<CefURLRequest> r = CefURLRequest::Create(req, new PrefetchClient(engine_, j->id, key, info, reqh, start >= 0), Core::Get()->context(false));
  Trace("prefetch launch job=" + std::to_string(j->id) + " range=" + std::to_string(start) + "-" + std::to_string(end) + (r ? "" : " FAILED") + " " + url);
  if (!r) return false;
  requests_.insert(r);
  j->inflight.insert(key);
  ++j->active;
  return true;
}

void Prefetcher::Schedule(Job* j) {
  if (j->done || j->unsupported || j->errors >= 4 || !engine_->prefetch_enabled()) return;
  CacheStore* store = engine_->store();
  rb::media::MediaInfo mi;
  mi.total_bytes = j->total;
  mi.duration_sec = j->duration;
  if (j->hls && j->duration > 0 && j->fetched > 0 && !j->done_segs.empty()) {
    double fetched_sec = 0;
    for (auto i : j->done_segs) if (i >= 0 && i < static_cast<int64_t>(j->segs.size())) fetched_sec += j->segs[i].duration;
    if (fetched_sec > 0) mi.bitrate_kbps = j->fetched * 8.0 / 1000.0 / fetched_sec;
  }
  if (j->hls) {
    for (size_t i = 0; i < j->seg_pos && i < j->segs.size(); ++i) mi.position_sec += j->segs[i].duration;
    if (mi.bitrate_kbps > 0 && j->duration > 0) mi.total_bytes = static_cast<int64_t>(mi.bitrate_kbps * 1000 / 8 * j->duration);
  }
  rb::media::NetMetrics nm = engine_->NetSnapshot();
  j->budget = rb::media::ComputeBudget(engine_->mode(), nm, engine_->SysSnapshot(), mi);
  const rb::media::Budget& b = j->budget;
  Trace("schedule job=" + std::to_string(j->id) + " prefetch=" + (b.prefetch ? "1" : "0") + " whole=" + (b.whole_asset ? "1" : "0") + " aheadBytes=" +
        std::to_string(b.ahead_bytes) + " parallel=" + std::to_string(b.parallel) + " total=" + std::to_string(j->total) + " pos=" + std::to_string(j->player_pos) +
        " active=" + std::to_string(j->active) + " (" + b.reason + ")");
  if (!b.prefetch) {
    j->note = "режим без предзагрузки: " + b.reason;
    return;
  }
  j->note = b.reason;
  int parallel = std::clamp(b.parallel, 1, 6);

  if (!j->hls) {
    // The player's own transfer commits only when it ends, so there may be no entry yet: the size
    // comes from the response that created the job and coverage starts empty.
    auto e = store->Find(j->url);
    int64_t total = e && e->total_size > 0 ? e->total_size : j->total;
    if (total <= 0) return;
    j->total = total;
    int64_t target_end = b.whole_asset ? total : std::min(total, j->player_pos + std::max<int64_t>(b.ahead_bytes, kChunk));
    std::vector<ByteRange> have;
    if (e) have = store->Coverage(e->id);
    if (auto it = live_.find(j->url); it != live_.end())
      have.push_back({it->second.start, it->second.start + it->second.written->load() + kPlayerLead});
    for (int64_t s : j->inflight) have.push_back({s, s + kChunk - 1});
    std::sort(have.begin(), have.end(), [](auto& a, auto& b2) { return a.start < b2.start; });
    int64_t pos = j->player_pos;
    while (j->active < parallel && pos < target_end) {
      bool moved = false;
      for (auto& r : have) {
        if (r.start <= pos && r.end >= pos) {
          pos = r.end + 1;
          moved = true;
        }
      }
      if (moved) continue;
      if (pos >= target_end) break;
      int64_t gap_end = target_end;
      for (auto& r : have) if (r.start > pos) { gap_end = std::min(gap_end, r.start); break; }
      int64_t end = std::min(pos + kChunk, gap_end) - 1;
      if (!Launch(j, pos, j->url, pos, end)) break;
      have.push_back({pos, end});
      std::sort(have.begin(), have.end(), [](auto& a, auto& b2) { return a.start < b2.start; });
      pos = end + 1;
    }
    if (j->active == 0 && e && store->Covers(e->id, 0, total - 1)) {
      j->done = true;
      j->note = "весь файл в кэше";
    }
    return;
  }

  // HLS VOD: walk forward from the segment the player is on.
  int64_t now = rb::NowSec();
  auto have_seg = [&](const rb::media::Segment& s) {
    auto e = store->Find(s.url);
    if (!e || !CacheStore::IsFresh(*e, now)) return false;
    return s.byte_range ? store->Covers(e->id, s.byte_range->start, s.byte_range->end) : e->complete;
  };
  if (!j->init_url.empty() && !j->done_segs.count(-1) && !j->inflight.count(-1) && j->active < parallel) {
    auto e = store->Find(j->init_url);
    if (e && e->complete) j->done_segs.insert(-1);
    else Launch(j, -1, j->init_url, -1, -1);
  }
  double ahead = 0;
  bool all_done = true;
  for (size_t i = j->seg_pos; i < j->segs.size(); ++i) {
    if (!b.whole_asset && ahead > b.ahead_seconds) { all_done = false; break; }
    ahead += j->segs[i].duration;
    int64_t key = static_cast<int64_t>(i);
    if (j->done_segs.count(key)) continue;
    if (j->inflight.count(key)) { all_done = false; continue; }
    if (have_seg(j->segs[i])) { j->done_segs.insert(key); continue; }
    all_done = false;
    if (j->active >= parallel) break;
    auto& s = j->segs[i];
    if (!Launch(j, key, s.url, s.byte_range ? s.byte_range->start : -1, s.byte_range ? s.byte_range->end : -1)) break;
  }
  if (all_done && j->active == 0 && b.whole_asset && j->seg_pos == 0) {
    j->done = true;
    j->note = "все сегменты в кэше";
  }
}

void Prefetcher::OnUnitDone(int job_id, int64_t key, bool ok, int64_t bytes, bool unsupported) {
  for (auto& up : jobs_) {
    Job* j = up.get();
    if (j->id != job_id) continue;
    j->inflight.erase(key);
    j->active = std::max(0, j->active - 1);
    Trace("prefetch done job=" + std::to_string(job_id) + " key=" + std::to_string(key) + " ok=" + (ok ? "1" : "0") + " bytes=" + std::to_string(bytes) +
          (unsupported ? " range-unsupported" : ""));
    if (ok) {
      j->fetched += bytes;
      j->errors = 0;
      if (j->hls) j->done_segs.insert(key);
    } else {
      ++j->errors;
      if (unsupported) {
        j->unsupported = true;
        j->note = "сервер не поддерживает Range — предзагрузка невозможна";
      }
    }
    // back off after failures instead of hammering a broken link
    if (ok) Schedule(j);
    return;
  }
}

json Prefetcher::Status() {
  json a = json::array();
  for (auto& up : jobs_) {
    Job* j = up.get();
    int64_t covered = 0;
    if (!j->hls) {
      if (auto e = engine_->store()->Find(j->url)) covered = e->stored_bytes;
    }
    a.push_back({{"id", j->id}, {"type", j->hls ? "hls" : "progressive"}, {"url", j->url}, {"tab", j->tab_id}, {"total", j->total},
                 {"covered", covered}, {"playerPos", j->player_pos}, {"segments", j->segs.size()}, {"segmentsDone", j->done_segs.size()},
                 {"segPos", j->seg_pos}, {"active", j->active}, {"errors", j->errors}, {"done", j->done}, {"unsupported", j->unsupported},
                 {"fetched", j->fetched}, {"note", j->note}, {"aheadBytes", j->budget.ahead_bytes}, {"aheadSeconds", j->budget.ahead_seconds},
                 {"parallel", j->budget.parallel}, {"wholeAsset", j->budget.whole_asset}});
  }
  return a;
}

void Prefetcher::Shutdown() {
  for (auto& r : requests_) r->Cancel();
  requests_.clear();
  jobs_.clear();
}

// ---------------------------------------------------------------------------------------
class ReqHandler : public CefResourceRequestHandler {
 public:
  explicit ReqHandler(CacheEngine* e) : engine_(e) {}

  struct Req {
    int64_t start_ms = 0, ttfb_ms = -1;
    enum Mode { None, Serve, Revalidate } mode = None;
    Entry entry;
    int64_t s = 0, e = 0, total = 0;
    bool partial = false;
    int retries = 0;
    std::shared_ptr<TeeSink> sink;
    TabNetInfo info;
    bool live = false, is_media_rt = false;
    std::string url;
  };

  ReturnValue OnBeforeResourceLoad(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame>, CefRefPtr<CefRequest> request,
                                   CefRefPtr<CefCallback>) override {
    uint64_t id = request->GetIdentifier();
    Req& r = reqs_[id];
    int retries = r.retries;
    r = Req();
    r.retries = retries;
    r.start_ms = rb::NowMs();
    r.url = request->GetURL().ToString();
    ++engine_->active_requests;
    if (!engine_->enabled() || !browser || request->GetMethod() != "GET") return RV_CONTINUE;
    if (!engine_->TabInfo(browser->GetIdentifier(), &r.info) || r.info.priv) return RV_CONTINUE;  // private tabs never touch the store
    cef_resource_type_t rt = request->GetResourceType();
    r.is_media_rt = rt == RT_MEDIA;
    if (rt != RT_IMAGE && rt != RT_MEDIA && rt != RT_XHR && rt != RT_SUB_RESOURCE && rt != RT_OBJECT && rt != RT_MAIN_FRAME && rt != RT_SUB_FRAME)
      return RV_CONTINUE;
    std::string range_h = request->GetHeaderByName("Range").ToString();
    auto br = range_h.empty() ? std::nullopt : rb::cache::ParseRangeHeader(range_h);
    if (g_prefetcher) g_prefetcher->OnPlayerRequest(r.url, br ? br->start : (range_h.empty() ? 0 : -1));
    if (rt == RT_IMAGE || rt == RT_MEDIA) {
      // These types are owned by the engine: do not let Chromium's HTTP cache keep a second copy.
      request->SetFlags(request->GetFlags() | UR_FLAG_DISABLE_CACHE);
    }
    // A forced reload goes to the network.
    if (Tracing() && r.is_media_rt) Trace("media request range=[" + range_h + "] flags=" + std::to_string(request->GetFlags()) + " cc=[" +
                                          request->GetHeaderByName("Cache-Control").ToString() + "] " + r.url);
    if ((request->GetFlags() & UR_FLAG_SKIP_CACHE) || HasToken(request->GetHeaderByName("Cache-Control").ToString(), "no-cache") ||
        HasToken(request->GetHeaderByName("Pragma").ToString(), "no-cache"))
      return RV_CONTINUE;
    if (!range_h.empty() && !br) return RV_CONTINUE;  // multi-range / suffix range: not ours

    CacheStore* store = engine_->store();
    auto e = store->Find(r.url);
    Trace("lookup range=[" + range_h + "] flags=" + std::to_string(request->GetFlags()) + " found=" + (e ? "1" : "0") +
          (e ? " fresh=" + std::string(CacheStore::IsFresh(*e, rb::NowSec()) ? "1" : "0") + " complete=" + (e->complete ? "1" : "0") : "") + " " + r.url);
    if (!e) return RV_CONTINUE;
    // CORS: replay only to the origin the response was stored for (or when it allowed everyone).
    std::string origin = request->GetHeaderByName("Origin").ToString();
    std::string acao = Header(e->headers, "Access-Control-Allow-Origin");
    if (!origin.empty() && acao != "*" && acao != origin) return RV_CONTINUE;
    int64_t size = e->total_size >= 0 ? e->total_size : (e->complete ? e->stored_bytes : -1);
    if (CacheStore::IsFresh(*e, rb::NowSec())) {
      if (!br) {
        if (e->complete && size > 0) {
          r.mode = Req::Serve; r.s = 0; r.e = size - 1; r.total = size; r.partial = false;
        }
      } else if (size > 0 && br->start < size) {
        int64_t end = br->end < 0 ? size - 1 : std::min(br->end, size - 1);
        if (store->Covers(e->id, br->start, end)) {
          r.mode = Req::Serve; r.s = br->start; r.e = end; r.total = size; r.partial = true;
        }
      }
      if (r.mode == Req::Serve) r.entry = *e;
      Trace(std::string(r.mode == Req::Serve ? "serve " : "miss ") + std::to_string(r.s) + "-" + std::to_string(r.e) + "/" + std::to_string(size) +
            (br ? " covers=" + std::string(store->Covers(e->id, br->start, br->end < 0 ? size - 1 : br->end) ? "1" : "0") : "") + " " + r.url);
    } else if (!br && e->complete && (!e->etag.empty() || !e->last_modified.empty()) && r.retries == 0) {
      if (!e->etag.empty()) request->SetHeaderByName("If-None-Match", e->etag, true);
      if (!e->last_modified.empty()) request->SetHeaderByName("If-Modified-Since", e->last_modified, true);
      r.mode = Req::Revalidate;
      r.entry = *e;
    }
    return RV_CONTINUE;
  }

  CefRefPtr<CefResourceHandler> GetResourceHandler(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefRequest> request) override {
    auto it = reqs_.find(request->GetIdentifier());
    if (it == reqs_.end() || it->second.mode != Req::Serve) return nullptr;
    Req& r = it->second;
    return new CacheServeHandler(engine_, r.entry, r.partial ? r.s : -1, r.e, r.total, false);
  }

  bool OnResourceResponse(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefRequest> request, CefRefPtr<CefResponse> response) override {
    auto it = reqs_.find(request->GetIdentifier());
    if (it == reqs_.end()) return false;
    Req& r = it->second;
    if (r.ttfb_ms < 0) r.ttfb_ms = rb::NowMs() - r.start_ms;
    if (r.mode == Req::Revalidate && response->GetStatus() == 304) {
      // Still valid: extend the entry and restart the load so it is answered from the cache.
      CefResponse::HeaderMap hm;
      response->GetHeaderMap(hm);
      Headers resph = ToHeaders(hm);
      for (auto& kv : r.entry.headers)
        if (Header(resph, kv.first).empty()) resph.push_back(kv);
      CefRequest::HeaderMap qm;
      request->GetHeaderMap(qm);
      Headers reqh;
      for (auto& kv : ToHeaders(qm))
        if (!rb::IEquals(kv.first, "If-None-Match") && !rb::IEquals(kv.first, "If-Modified-Since")) reqh.push_back(kv);
      int64_t now = rb::NowSec();
      rb::cache::Policy p = rb::cache::EvaluatePolicy("GET", 200, reqh, resph, now, false);
      int64_t expires = p.storable && p.expires_at > now ? p.expires_at : now + 60;
      engine_->store()->Refresh(r.entry.id, expires, p.etag.empty() ? r.entry.etag : p.etag,
                                p.last_modified.empty() ? r.entry.last_modified : p.last_modified);
      ++engine_->revalidated;
      CefRequest::HeaderMap clean;
      for (auto& kv : qm)
        if (!rb::IEquals(kv.first.ToString(), "If-None-Match") && !rb::IEquals(kv.first.ToString(), "If-Modified-Since")) clean.insert(kv);
      request->SetHeaderMap(clean);
      r.retries = 1;
      --engine_->active_requests;
      return true;
    }
    return false;
  }

  CefRefPtr<CefResponseFilter> GetResourceResponseFilter(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefRequest> request,
                                                         CefRefPtr<CefResponse> response) override {
    auto it = reqs_.find(request->GetIdentifier());
    if (it == reqs_.end()) return nullptr;
    Req& r = it->second;
    if (r.mode == Req::Serve || r.info.tab_id == 0 || r.info.priv || !engine_->enabled() || request->GetMethod() != "GET") {
      Trace("no tee (mode/tab/private/method) tab=" + std::to_string(r.info.tab_id) + " " + r.url);
      return nullptr;
    }
    int status = response->GetStatus();
    std::string mime = response->GetMimeType().ToString();
    CefResponse::HeaderMap hm;
    response->GetHeaderMap(hm);
    Headers resph = ToHeaders(hm);
    auto sink = std::make_shared<TeeSink>();
    if (IsManifest(mime, r.url) && status == 200) {
      sink->is_manifest = true;  // parsed for the prefetcher, never stored (live playlists change)
      r.sink = sink;
      return new TeeFilter(engine_, sink, nullptr);
    }
    CefRequest::HeaderMap qm;
    request->GetHeaderMap(qm);
    if (!MakeWrite(r.url, status, ToHeaders(qm), resph, mime, r.info, &sink->wr, &sink->kind)) {
      Trace("not storable status=" + std::to_string(status) + " mime=" + mime + " " + r.url);
      return nullptr;
    }
    Trace("tee status=" + std::to_string(status) + " mime=" + mime + " total=" + std::to_string(sink->wr.total_size) + " " + r.url);
    sink->media = sink->kind == Kind::Video || sink->kind == Kind::Audio;
    r.sink = sink;
    std::shared_ptr<std::atomic<int64_t>> progress;
    if (sink->media && r.is_media_rt && sink->wr.total_size > 0 && g_prefetcher) {
      progress = std::make_shared<std::atomic<int64_t>>(0);
      sink->rolling = true;
      g_prefetcher->LiveBegin(r.url, sink->wr.range_start, progress);
      r.live = true;
      g_prefetcher->OnProgressive(r.url, r.info, sink->wr.total_size, sink->wr.range_start, mime);
    }
    return new TeeFilter(engine_, sink, progress);
  }

  void OnResourceLoadComplete(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefRequest> request, CefRefPtr<CefResponse>,
                              URLRequestStatus status, int64_t received) override {
    auto it = reqs_.find(request->GetIdentifier());
    Trace("complete status=" + std::to_string(status) + " received=" + std::to_string(received) + " known=" + (it == reqs_.end() ? "0" : "1") + " " +
          request->GetURL().ToString());
    if (it == reqs_.end()) return;
    Req r = std::move(it->second);
    reqs_.erase(it);
    --engine_->active_requests;
    int64_t now = rb::NowMs();
    if (r.mode != Req::Serve && status == UR_SUCCESS && received > 0)
      engine_->meter().AddRequest(static_cast<size_t>(received), static_cast<double>(now - r.start_ms), static_cast<double>(std::max<int64_t>(r.ttfb_ms, 0)));
    if (r.live && g_prefetcher) g_prefetcher->LiveEnd(r.url);
    if (!r.sink) return;
    auto sink = r.sink;
    CacheEngine* e = engine_;
    bool ok = status == UR_SUCCESS;
    TabNetInfo info = r.info;
    std::string url = r.url;
    e->PostCache([=] {
      if (sink->is_manifest) {
        if (ok && !sink->manifest.empty()) {
          std::string text = sink->manifest;
          PostIO([=] { if (g_prefetcher) g_prefetcher->OnManifest(url, text, info); });
        }
        return;
      }
      int64_t bytes = sink->bytes;
      bool started = sink->started, failed = sink->failed;
      bool stored = sink->Finish(ok);
      Trace(std::string(stored ? "stored" : "dropped") + " ok=" + (ok ? "1" : "0") + " bytes=" + std::to_string(bytes) + " started=" + (started ? "1" : "0") +
            " failed=" + (failed ? "1" : "0") + " " + url);
      if (stored) {
        ++e->stored;
        e->NoteStored();
      }
    });
  }

 private:
  CacheEngine* engine_;
  std::map<uint64_t, Req> reqs_;
  IMPLEMENT_REFCOUNTING(ReqHandler);
};

json EntryJson(const Entry& e) {
  return {{"id", e.id}, {"url", e.url}, {"site", e.site}, {"mime", e.mime}, {"kind", rb::ToLower(rb::cache::KindName(e.kind))},
          {"total", e.total_size}, {"stored", e.stored_bytes}, {"complete", e.complete}, {"pinned", e.pinned}, {"segments", e.segments},
          {"created", e.created}, {"lastAccess", e.last_access}, {"expires", e.expires_at}, {"title", e.title}, {"pageUrl", e.page_url},
          {"sha256", e.sha256}, {"fresh", CacheStore::IsFresh(e, rb::NowSec())},
          {"disposition", Header(e.headers, "Content-Disposition")}};
}

std::optional<Kind> KindFromName(const std::string& n) {
  for (Kind k : {Kind::Image, Kind::Video, Kind::Audio, Kind::Document, Kind::File})
    if (rb::ToLower(rb::cache::KindName(k)) == n) return k;
  return std::nullopt;
}

}  // namespace

rb::media::Mode CacheEngine::ModeFromString(const std::string& s) {
  using M = rb::media::Mode;
  return s == "economy" ? M::Economy : s == "balanced" ? M::Balanced : s == "extended" ? M::Extended : s == "full" ? M::FullVideo : M::Adaptive;
}

CacheEngine::CacheEngine() = default;
CacheEngine::~CacheEngine() = default;

void CacheEngine::PostCache(std::function<void()> fn) {
  if (CefRefPtr<CefTaskRunner> r = runner_) r->PostTask(new FnTask(std::move(fn)));
}

void CacheEngine::ApplyLimits() {
  auto& s = Core::Get()->settings();
  rb::cache::Limits l;
  l.max_disk_bytes = static_cast<int64_t>(s.Get<int>("cache.max_disk_mb")) << 20;
  l.max_entry_bytes = static_cast<int64_t>(s.Get<int>("cache.max_entry_mb")) << 20;
  l.l1_bytes = static_cast<int64_t>(s.Get<int>("cache.l1_mb")) << 20;
  enabled_ = s.Get<bool>("cache.enabled");
  prefetch_ = s.Get<bool>("media.prefetch");
  mode_ = ModeFromString(s.Get<std::string>("media.buffer_mode"));
  if (store_) PostCache([this, l] { store_->SetLimits(l); });
}

void CacheEngine::Start() {
  auto& s = Core::Get()->settings();
  rb::cache::Limits l;
  l.max_disk_bytes = static_cast<int64_t>(s.Get<int>("cache.max_disk_mb")) << 20;
  l.max_entry_bytes = static_cast<int64_t>(s.Get<int>("cache.max_entry_mb")) << 20;
  l.l1_bytes = static_cast<int64_t>(s.Get<int>("cache.l1_mb")) << 20;
  std::string err;
  store_ = CacheStore::Open(GetPaths().profile_dir / "cache", l, &err);
  if (!store_) rb::Log("cache", "store unavailable, caching disabled: " + err);
  thread_ = CefThread::CreateThread("rb-cache");
  runner_ = thread_->GetTaskRunner();
  handler_ = new ReqHandler(this);
  running_ = true;
  ApplyLimits();
  s.Subscribe("cache.", [this](std::string_view, const json&) { PostUI([this] { ApplyLimits(); }); });
  s.Subscribe("media.", [this](std::string_view, const json&) { PostUI([this] { ApplyLimits(); }); });
  PostIO([this] { g_prefetcher = new Prefetcher(this); });
  RegisterIpc();
  SyncTabs();
}

void CacheEngine::StopPrefetch() {
  prefetch_ = false;
  PostIO([] {
    if (!g_prefetcher) return;
    g_prefetcher->Shutdown();
    delete g_prefetcher;
    g_prefetcher = nullptr;
  });
}

void CacheEngine::Stop() {
  running_ = false;
  enabled_ = false;
  if (thread_) thread_->Stop();  // drains queued writes
  runner_ = nullptr;
  thread_ = nullptr;
  store_.reset();
}

void CacheEngine::SyncTabs() {
  std::map<int, TabNetInfo> m;
  std::set<int64_t> live;
  for (auto& t : Core::Get()->tabs().tabs()) {
    live.insert(t->id);
    if (!t->browser) continue;
    m[t->browser->GetIdentifier()] = {t->id, t->priv, t->failed_url.empty() ? t->url : t->failed_url, t->title};
  }
  // metrics the prefetch budget needs, refreshed with every tab sync / memory tick
  rb::media::SysMetrics sys;
  if (auto* mem = Core::Get()->mem()) {
    auto ss = mem->sys();
    sys.free_ram_bytes = ss.avail_phys;
    sys.free_commit_bytes = ss.commit_free;
  }
  sys.free_disk_bytes = rb::mem::DiskFreeBytes(GetPaths().profile_dir);
  {
    std::lock_guard lk(mu_);
    tab_info_ = std::move(m);
    live_tabs_ = std::move(live);
    sys.cache_free_bytes = sys_.cache_free_bytes;
    sys_ = sys;
  }
  if (store_) {
    int64_t max_disk = static_cast<int64_t>(Core::Get()->settings().Get<int>("cache.max_disk_mb")) << 20;
    PostCache([this, max_disk] {
      int64_t used = store_->Stats().disk_bytes;
      std::lock_guard lk(mu_);
      sys_.cache_free_bytes = std::max<int64_t>(0, max_disk - used);
    });
  }
}

bool CacheEngine::TabInfo(int browser_id, TabNetInfo* out) {
  std::lock_guard lk(mu_);
  auto it = tab_info_.find(browser_id);
  if (it == tab_info_.end()) return false;
  *out = it->second;
  return true;
}

bool CacheEngine::TabAlive(int64_t tab_id) {
  std::lock_guard lk(mu_);
  return live_tabs_.count(tab_id) > 0;
}

rb::media::SysMetrics CacheEngine::SysSnapshot() {
  std::lock_guard lk(mu_);
  return sys_;
}

rb::media::NetMetrics CacheEngine::NetSnapshot() {
  rb::net::NetQuality q = meter_.Snapshot();
  rb::media::NetMetrics n;
  n.throughput_kbps = q.throughput_kbps;
  n.rtt_ms = q.rtt_ms;
  n.loss_pct = q.loss_pct;
  n.parallel_requests = static_cast<int>(active_requests.load());
  n.metered_or_proxy = Core::Get()->settings().Get<std::string>("net.mode") == "proxy";
  return n;
}

void CacheEngine::NoteStored() {
  if (note_pending_.exchange(true)) return;
  PostUIDelayed([this] {
    note_pending_ = false;
    if (running_) Core::Get()->Emit("cache", json::object());
  }, 1500);
}

CefRefPtr<CefResourceHandler> CacheEngine::CreateEntryHandler(int64_t id, CefRefPtr<CefRequest> request) {
  if (!store_) return nullptr;
  auto e = store_->Get(id);
  if (!e || !e->complete) return nullptr;
  int64_t size = e->total_size >= 0 ? e->total_size : e->stored_bytes;
  if (size <= 0) return nullptr;
  int64_t s = 0, end = size - 1;
  bool partial = false;
  std::string range_h = request->GetHeaderByName("Range").ToString();
  if (!range_h.empty()) {
    auto br = rb::cache::ParseRangeHeader(range_h);
    if (!br || br->start >= size) return nullptr;
    s = br->start;
    end = br->end < 0 ? size - 1 : std::min(br->end, size - 1);
    partial = true;
  }
  if (!store_->Covers(id, s, end)) return nullptr;
  return new CacheServeHandler(this, *e, partial ? s : -1, end, size, true);
}

void CacheEngine::RegisterIpc() {
  Ipc* ipc = Core::Get()->ipc();
  auto need = [this](const Call& c) {
    if (!store_) c.Fail("кэш недоступен");
    return store_ != nullptr;
  };
  ipc->On("cache.query", [this, need](const Call& c) {
    if (!need(c)) return;
    rb::cache::QueryOptions q;
    if (c.args.contains("kinds"))
      for (auto& k : c.args["kinds"])
        if (auto kind = KindFromName(k.get<std::string>())) q.kinds.insert(*kind);
    q.search = c.args.value("search", "");
    q.site = c.args.value("site", "");
    q.complete_only = c.args.value("complete", false);
    q.partial_only = c.args.value("partial", false);
    q.pinned_only = c.args.value("pinned", false);
    std::string sort = c.args.value("sort", "lastAccess");
    using S = rb::cache::QueryOptions::Sort;
    q.sort = sort == "created" ? S::Created : sort == "size" ? S::Size : sort == "site" ? S::Site : sort == "name" ? S::Name : S::LastAccess;
    q.ascending = c.args.value("asc", false);
    q.limit = c.args.value("limit", 300);
    q.offset = c.args.value("offset", 0);
    PostCache([this, c, q] {
      json a = json::array();
      for (auto& e : store_->Query(q)) a.push_back(EntryJson(e));
      c.Ok({{"items", a}});
    });
  });
  ipc->On("cache.find", [this, need](const Call& c) {
    if (!need(c)) return;
    std::string url = c.args.value("url", "");
    PostCache([this, c, url] {
      auto e = store_->Find(url);
      if (!e) return c.Ok({{"found", false}});
      json cov = json::array();
      for (auto& r : store_->Coverage(e->id)) cov.push_back({r.start, r.end});
      c.Ok({{"found", true}, {"entry", EntryJson(*e)}, {"coverage", cov}});
    });
  });
  ipc->On("cache.sites", [this, need](const Call& c) {
    if (!need(c)) return;
    PostCache([this, c] {
      json a = json::array();
      for (auto& s : store_->Sites()) a.push_back({{"site", s.site}, {"entries", s.entries}, {"bytes", s.bytes}});
      c.Ok({{"items", a}});
    });
  });
  ipc->On("cache.stats", [this, need](const Call& c) {
    if (!need(c)) return;
    auto& s = Core::Get()->settings();
    json limits = {{"maxDiskMb", s.Get<int>("cache.max_disk_mb")}, {"maxEntryMb", s.Get<int>("cache.max_entry_mb")}, {"l1Mb", s.Get<int>("cache.l1_mb")}};
    PostCache([this, c, limits] {
      auto st = store_->Stats();
      json kinds = json::object();
      for (Kind k : {Kind::Image, Kind::Video, Kind::Audio, Kind::Document, Kind::File})
        kinds[rb::ToLower(rb::cache::KindName(k))] = st.per_kind_bytes[static_cast<int>(k)];
      c.Ok({{"diskBytes", st.disk_bytes}, {"logicalBytes", st.logical_bytes}, {"entries", st.entries}, {"complete", st.complete},
            {"partial", st.partial}, {"perKind", kinds}, {"l1Bytes", st.l1_bytes}, {"l1Items", st.l1_items}, {"l1Hits", st.l1_hits},
            {"l1Misses", st.l1_misses}, {"evictions", st.evictions}, {"limits", limits}, {"enabled", enabled_.load()},
            {"hits", hits.load()}, {"hitBytes", hit_bytes.load()}, {"revalidated", revalidated.load()}, {"stored", stored.load()},
            {"prefetchedBytes", prefetched_bytes.load()}});
    });
  });
  ipc->On("cache.pin", [this, need](const Call& c) {
    if (!need(c)) return;
    int64_t id = c.args.value("id", int64_t{0});
    bool pinned = c.args.value("pinned", true);
    PostCache([this, c, id, pinned] { store_->Pin(id, pinned) ? c.Ok() : c.Fail("нет такой записи"); });
  });
  ipc->On("cache.remove", [this, need](const Call& c) {
    if (!need(c)) return;
    std::vector<int64_t> ids = c.args.value("ids", std::vector<int64_t>{});
    PostCache([this, c, ids] { store_->Remove(ids); c.Ok(); NoteStored(); });
  });
  ipc->On("cache.clear", [this, need](const Call& c) {
    if (!need(c)) return;
    rb::cache::ClearScope scope;
    std::string type = c.args.value("scope", "unpinned");
    using T = rb::cache::ClearScope;
    if (type == "all") scope.type = T::All;
    else if (type == "site") { scope.type = T::Site; scope.site = c.args.value("site", ""); }
    else if (type == "kind") {
      auto k = KindFromName(c.args.value("kind", ""));
      if (!k) return c.Fail("неизвестный тип");
      scope.type = T::Kind;
      scope.kind = *k;
    } else if (type == "older") { scope.type = T::OlderThan; scope.seconds = c.args.value("seconds", int64_t{86400}); }
    else scope.type = T::Unpinned;
    PostCache([this, c, scope] { store_->Clear(scope); c.Ok(); NoteStored(); });
  });
  ipc->On("cache.verify", [this, need](const Call& c) {
    if (!need(c)) return;
    int64_t id = c.args.value("id", int64_t{0});
    PostCache([this, c, id] {
      static const char* names[] = {"ok", "not_found", "incomplete", "corrupt", "io_error"};
      c.Ok({{"result", names[static_cast<int>(store_->Verify(id))]}});
    });
  });
  // MOVE (not copy) entries out of the cache into a folder the user picks.
  ipc->On("cache.move", [this, need](const Call& c) {
    if (!need(c)) return;
    std::vector<int64_t> ids = c.args.value("ids", std::vector<int64_t>{});
    if (ids.empty()) return c.Fail("ничего не выбрано");
    auto run = [this, c, ids](std::filesystem::path dest) {
      PostCache([this, c, ids, dest] {
        static const char* names[] = {"moved", "not_found", "incomplete", "busy", "integrity_failed", "io_error"};
        json a = json::array();
        int moved = 0;
        for (auto& r : store_->MoveOut(ids, dest)) {
          if (r.status == rb::cache::MoveResult::Moved) ++moved;
          a.push_back({{"id", r.id}, {"status", names[r.status]}, {"dest", rb::WideToUtf8(r.dest.wstring())}, {"message", r.message},
                       {"alsoRemoved", r.also_removed}});
        }
        rb::Log("cache", "move out: " + std::to_string(moved) + "/" + std::to_string(ids.size()) + " moved");
        c.Ok({{"results", a}, {"moved", moved}, {"dest", rb::WideToUtf8(dest.wstring())}});
        NoteStored();
      });
    };
    std::string dest = c.args.value("dest", "");
    if (!dest.empty()) return run(rb::Utf8ToWide(dest));
    RunFileDialog(c.browser, FILE_DIALOG_OPEN_FOLDER, "Куда переместить файлы из кэша", "", [c, run](const std::vector<CefString>& paths) {
      if (paths.empty()) return c.Ok({{"cancelled", true}});
      run(paths[0].ToWString());
    });
  });
  ipc->On("cache.clearHttp", [](const Call& c) {
    Core::Get()->context(false)->ClearHttpCache(new NoopCompletion);
    c.Ok();
  });
  ipc->On("media.status", [this](const Call& c) {
    rb::net::NetQuality q = meter_.Snapshot();
    rb::media::Budget b = rb::media::ComputeBudget(mode_, NetSnapshot(), SysSnapshot(), rb::media::MediaInfo{});
    json base = {{"mode", Core::Get()->settings().Get<std::string>("media.buffer_mode")}, {"prefetch", prefetch_.load()},
                 {"net", {{"throughputKbps", q.throughput_kbps}, {"rttMs", q.rtt_ms}, {"lossPct", q.loss_pct},
                          {"parallel", active_requests.load()}}},
                 {"budget", {{"prefetch", b.prefetch}, {"aheadSeconds", b.ahead_seconds}, {"aheadBytes", b.ahead_bytes}, {"parallel", b.parallel},
                             {"l1Bytes", b.l1_bytes}, {"mseVideoMb", b.mse_video_mb}, {"mseAudioMb", b.mse_audio_mb},
                             {"wholeAsset", b.whole_asset}, {"reason", b.reason}}}};
    PostIO([c, base]() mutable {
      base["jobs"] = g_prefetcher ? g_prefetcher->Status() : json::array();
      c.Ok(base);
    });
  });
}

}  // namespace rbapp
