// Adaptive Memory Manager: measures real per-tab cost, classifies tabs with rb::mem::Evaluate
// and applies freeze / discard. It never trims working sets.
#pragma once
#include "core.h"
#include "mem/metrics.h"
#include "mem/policy.h"

namespace rbapp {

class MemManager {
 public:
  void Start();
  void Stop() { running_ = false; }
  void OnFacts(CefRefPtr<CefBrowser> browser, bool is_main, int seq, uint32_t pid, int flags, int scroll_y);
  void OnBrowserClosed(CefRefPtr<CefBrowser> browser) {}
  json Snapshot();
  void TickNow() { Tick(false); }
  rb::mem::SysSample sys() const { return sys_; }

 private:
  void Tick(bool reschedule);
  rb::mem::PolicyConfig Config();
  rb::mem::ProcSampler sampler_;
  rb::mem::SysSample sys_{};
  json processes_ = json::array();
  int64_t total_private_ = 0, total_ws_ = 0;
  std::string pressure_ = "normal";
  int64_t freezes_ = 0, discards_ = 0;
  bool running_ = false;
};

}  // namespace rbapp
