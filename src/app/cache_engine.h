// Unified Cache & Media Engine (app side).
//  - tees eligible responses into rb::cache::CacheStore (L1 RAM + L2 NVMe, one SQLite index)
//  - serves fresh entries / covered byte ranges back to the renderer, revalidates stale ones
//  - prefetches VOD media ahead of the player (progressive ranges, HLS VOD segments)
// The HTTP cache of Chromium stays in charge of HTML/JS/CSS; this engine owns images, media,
// documents and files, which is also what about:mediagallery lists.
#pragma once
#include <atomic>
#include <mutex>

#include "cache/cache_store.h"
#include "core.h"
#include "include/cef_resource_request_handler.h"
#include "media/buffer_policy.h"
#include "net/scoring.h"

namespace rbapp {

struct TabNetInfo {
  int64_t tab_id = 0;
  bool priv = false;
  std::string page_url, title;
};

class CacheEngine {
 public:
  CacheEngine();
  ~CacheEngine();
  void Start();
  void StopPrefetch();  // while the message loop still runs
  void Stop();

  CefRefPtr<CefResourceRequestHandler> request_handler() { return handler_; }
  // rb://cache/<id> for the gallery (range aware). Null when the entry cannot be served.
  CefRefPtr<CefResourceHandler> CreateEntryHandler(int64_t id, CefRefPtr<CefRequest> request);

  rb::cache::CacheStore* store() { return store_.get(); }
  rb::net::NetMeter& meter() { return meter_; }
  void PostCache(std::function<void()> fn);
  bool enabled() const { return enabled_ && store_; }
  bool prefetch_enabled() const { return prefetch_; }
  rb::media::Mode mode() const { return mode_; }
  static rb::media::Mode ModeFromString(const std::string& s);

  // UI thread: keeps the IO-thread view of tabs (private flag, page URL) current.
  void SyncTabs();
  bool TabInfo(int browser_id, TabNetInfo* out);
  bool TabAlive(int64_t tab_id);

  rb::media::SysMetrics SysSnapshot();
  rb::media::NetMetrics NetSnapshot();
  void NoteStored();  // throttled "cache" event for open galleries

  // counters (any thread)
  std::atomic<int64_t> hits{0}, hit_bytes{0}, revalidated{0}, stored{0}, prefetched_bytes{0}, active_requests{0};

 private:
  void RegisterIpc();
  void ApplyLimits();
  std::unique_ptr<rb::cache::CacheStore> store_;
  CefRefPtr<CefThread> thread_;
  CefRefPtr<CefTaskRunner> runner_;  // CefThread::IsRunning() is only valid on the creating thread; post through the runner
  CefRefPtr<CefResourceRequestHandler> handler_;
  rb::net::NetMeter meter_;
  std::atomic<bool> enabled_{true}, prefetch_{true};
  std::atomic<rb::media::Mode> mode_{rb::media::Mode::Adaptive};
  std::mutex mu_;
  std::map<int, TabNetInfo> tab_info_;       // browser id -> info
  std::set<int64_t> live_tabs_;
  rb::media::SysMetrics sys_{};
  std::atomic<bool> note_pending_{false};
  bool running_ = false;
};

}  // namespace rbapp
