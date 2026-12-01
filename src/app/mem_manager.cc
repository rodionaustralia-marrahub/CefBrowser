#include "mem_manager.h"

#include <windows.h>
#include <tlhelp32.h>
#include <winternl.h>

#include "app.h"
#include "common/util.h"
#include "ipc.h"
#include "store/settings.h"

namespace rbapp {

namespace {

const int kTickMs = 5000;

// CEF process type from the child's command line ("renderer", "gpu-process", "utility:network", ...).
std::string ProcessType(uint32_t pid) {
  if (pid == GetCurrentProcessId()) return "browser";
  HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!h) return "child";
  std::string type = "child";
  BYTE buf[8192];
  ULONG len = 0;
  // ProcessCommandLineInformation = 60
  if (NT_SUCCESS(NtQueryInformationProcess(h, static_cast<PROCESSINFOCLASS>(60), buf, sizeof buf, &len))) {
    auto* us = reinterpret_cast<UNICODE_STRING*>(buf);
    std::string cmd = rb::WideToUtf8(std::wstring_view(us->Buffer, us->Length / sizeof(wchar_t)));
    auto grab = [&](const char* key) -> std::string {
      auto p = cmd.find(key);
      if (p == std::string::npos) return {};
      p += strlen(key);
      auto e = cmd.find_first_of(" \"", p);
      return cmd.substr(p, e == std::string::npos ? std::string::npos : e - p);
    };
    std::string t = grab("--type=");
    if (!t.empty()) type = t;
    std::string sub = grab("--utility-sub-type=");
    if (!sub.empty()) {
      auto dot = sub.find('.');
      type += ":" + (dot == std::string::npos ? sub : sub.substr(0, dot));
    }
  }
  CloseHandle(h);
  return type;
}

std::vector<uint32_t> FamilyPids() {
  std::vector<uint32_t> pids{GetCurrentProcessId()};
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE) return pids;
  PROCESSENTRY32W pe{sizeof pe};
  for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe))
    if (pe.th32ParentProcessID == GetCurrentProcessId()) pids.push_back(pe.th32ProcessID);
  CloseHandle(snap);
  return pids;
}

}  // namespace

rb::mem::PolicyConfig MemManager::Config() {
  auto& s = Core::Get()->settings();
  rb::mem::PolicyConfig c;
  c.enabled = s.Get<bool>("mem.enabled");
  c.freeze_after_sec = s.Get<int>("mem.freeze_after_sec");
  c.discard_after_sec = s.Get<int>("mem.discard_after_sec");
  c.max_loaded_tabs = s.Get<int>("mem.max_loaded_tabs");
  c.freeze_enabled = s.Get<bool>("mem.freeze_enabled");
  c.discard_enabled = s.Get<bool>("mem.discard_enabled");
  return c;
}

void MemManager::Start() {
  running_ = true;
  Ipc* ipc = Core::Get()->ipc();
  ipc->On("mem.snapshot", [this](const Call& c) {
    Tick(false);
    c.Ok(Snapshot());
  });
  ipc->On("mem.action", [](const Call& c) {
    int64_t id = c.args.value("tab", int64_t{0});
    std::string a = c.args.value("action", "");
    TabManager& tabs = Core::Get()->tabs();
    Tab* t = tabs.ById(id);
    if (!t) return c.Fail("no such tab");
    if (a == "discard") {
      if (tabs.IsVisible(id)) return c.Fail("активную вкладку нельзя выгрузить");
      tabs.Discard(id, "выгружена вручную");
    } else if (a == "freeze") {
      if (tabs.IsVisible(id)) return c.Fail("активную вкладку нельзя заморозить");
      tabs.SetFrozen(id, true, "заморожена вручную");
    } else if (a == "unfreeze") {
      tabs.SetFrozen(id, false, "разморожена вручную");
    } else if (a == "protect" || a == "unprotect") {
      t->protect = a == "protect";
      tabs.Changed();
    } else if (a == "restore") {
      tabs.EnsureLoaded(t);
      tabs.Changed();
    } else {
      return c.Fail("unknown action");
    }
    c.Ok();
  });
  PostUIDelayed([this] { Tick(true); }, 1500);
}

void MemManager::OnFacts(CefRefPtr<CefBrowser> browser, bool is_main, int seq, uint32_t pid, int flags, int scroll_y) {
  Tab* t = Core::Get()->tabs().ByBrowser(browser);
  if (!t || seq != t->probe_seq) return;
  t->probe_flags_accum |= flags;
  t->pids.insert(pid);
  if (is_main) {
    t->pid = pid;
    t->scroll_y = scroll_y;
  }
}

void MemManager::Tick(bool reschedule) {
  if (!running_ || Core::Get()->shutting_down()) return;
  if (reschedule) PostUIDelayed([this] { Tick(true); }, kTickMs);
  TabManager& tabs = Core::Get()->tabs();

  // 1. commit the answers of the previous probe round, start the next one
  for (auto& up : tabs.tabs()) {
    Tab* t = up.get();
    if (!t->browser) continue;
    if (!t->frozen) {  // a frozen page cannot answer; its facts stay as they were when it froze
      int f = t->probe_flags_accum;
      t->playing = (f & kFactPlaying) != 0;
      t->audible = (f & kFactAudible) != 0;
      t->dirty_form = (f & kFactDirtyForm) != 0;
      t->webrtc = (f & kFactWebRtc) != 0;
    }
  }

  // 2. measure every process of the browser once
  sys_ = rb::mem::SampleSystem();
  sampler_.RefreshGpu();
  std::map<uint32_t, rb::mem::ProcSample> samples;
  processes_ = json::array();
  total_private_ = total_ws_ = 0;
  for (uint32_t pid : FamilyPids()) {
    auto s = sampler_.Sample(pid);
    if (!s.alive) continue;
    samples[pid] = s;
    total_private_ += s.private_bytes;
    total_ws_ += s.working_set;
    processes_.push_back({{"pid", pid}, {"type", ProcessType(pid)}, {"privateBytes", s.private_bytes}, {"workingSet", s.working_set},
                          {"cpu", s.cpu_pct}, {"gpuBytes", s.gpu_dedicated_bytes}});
  }

  // 3. facts -> policy -> actions
  std::vector<rb::mem::TabFacts> facts;
  for (auto& up : tabs.tabs()) {
    Tab* t = up.get();
    t->private_bytes = t->working_set = t->gpu_bytes = 0;
    t->cpu_pct = 0;
    if (t->pid && !t->pids.count(t->pid)) t->pids.insert(t->pid);
    for (uint32_t pid : t->pids) {
      auto it = samples.find(pid);
      if (it == samples.end()) continue;
      t->private_bytes += it->second.private_bytes;
      t->working_set += it->second.working_set;
      t->cpu_pct += it->second.cpu_pct;
      if (it->second.gpu_dedicated_bytes > 0) t->gpu_bytes += it->second.gpu_dedicated_bytes;
    }
    rb::mem::TabFacts f;
    f.id = t->id;
    f.is_active = tabs.IsVisible(t->id);  // every visible pane counts as active
    f.loaded = t->browser != nullptr;
    f.frozen = t->frozen;
    f.pinned_protected = t->protect;
    f.audible = t->audible && !t->muted;
    f.playing_media = t->playing;
    f.capturing = t->capturing;
    f.webrtc = t->webrtc;
    f.downloading = t->downloads > 0;
    f.dirty_form = t->dirty_form || t->post_page;  // a POST result page is as unrecoverable as an unsaved form
    f.devtools_open = t->browser && t->browser->GetHost()->HasDevTools();
    f.internal_page = IsInternalUrl(t->url);
    f.last_active_ms = t->last_active_ms;
    f.private_bytes = t->private_bytes;
    f.cpu_pct = t->cpu_pct;
    f.gpu_bytes = t->gpu_bytes;
    facts.push_back(f);
  }
  rb::mem::Pressure p{sys_.avail_phys, sys_.commit_free, sys_.total_phys, sys_.memory_load_pct};
  rb::mem::PolicyConfig cfg = Config();
  auto level = rb::mem::Classify(p, cfg);
  pressure_ = level == rb::mem::PressureLevel::Critical ? "critical" : level == rb::mem::PressureLevel::Low ? "low" : "normal";
  for (auto& d : rb::mem::Evaluate(facts, p, cfg, rb::NowMs())) {
    Tab* t = tabs.ById(d.tab_id);
    if (!t || t->discarding || t->closing) continue;
    t->state = rb::ToLower(rb::mem::StateName(d.state));
    if (d.action == rb::mem::Action::None) {
      if (!d.reason.empty()) t->reason = d.reason;
      continue;
    }
    if (!t->browser) continue;  // browser still being created
    // Hysteresis under memory pressure. The policy may ask to unload a tab the user left a moment ago;
    // doing that makes tabs reload on every switch when the whole machine is short of RAM. A tab must
    // have been in the background for a while, and must have a measured cost, before pressure unloads it.
    if (level != rb::mem::PressureLevel::Normal && d.action != rb::mem::Action::Unfreeze) {
      int64_t idle_ms = rb::NowMs() - t->last_active_ms;
      int64_t grace_ms = d.action == rb::mem::Action::Freeze ? 10000 : level == rb::mem::PressureLevel::Critical ? 15000 : 60000;
      if (idle_ms < grace_ms || (d.action == rb::mem::Action::Discard && t->private_bytes == 0)) {
        t->reason = "ждёт: в фоне " + std::to_string(idle_ms / 1000) + " с из " + std::to_string(grace_ms / 1000) + " с до действия при нехватке памяти";
        // While the unload waits, at least stop the page from running.
        if (d.action == rb::mem::Action::Discard && !t->frozen && idle_ms >= 10000 && cfg.freeze_enabled) {
          ++freezes_;
          tabs.SetFrozen(t->id, true, "заморожена до выгрузки: мало памяти");
        }
        continue;
      }
    }
    switch (d.action) {
      case rb::mem::Action::Freeze: ++freezes_; tabs.SetFrozen(t->id, true, d.reason); break;
      case rb::mem::Action::Unfreeze: tabs.SetFrozen(t->id, false, d.reason); break;
      case rb::mem::Action::Discard: ++discards_; tabs.Discard(t->id, d.reason); break;
      default: break;
    }
  }
  // 4. next probe round: every frame (including out-of-process iframes) reports its activity
  for (auto& up : tabs.tabs()) {
    Tab* t = up.get();
    if (!t->browser || t->discarding || t->closing) continue;
    t->probe_flags_accum = 0;
    ++t->probe_seq;
    if (t->frozen) continue;
    t->pids.clear();
    if (IsInternalUrl(t->url)) continue;
    std::vector<CefString> ids;
    t->browser->GetFrameIdentifiers(ids);
    for (auto& fid : ids) {
      CefRefPtr<CefFrame> frame = t->browser->GetFrameByIdentifier(fid);
      if (!frame || !frame->IsValid()) continue;
      CefRefPtr<CefProcessMessage> m = CefProcessMessage::Create(kMsgProbe);
      m->GetArgumentList()->SetInt(0, t->probe_seq);
      frame->SendProcessMessage(PID_RENDERER, m);
    }
  }
  tabs.Changed();
  Core::Get()->Emit("mem",{{"totalPrivate", total_private_}, {"pressure", pressure_}, {"availPhys", sys_.avail_phys},
                            {"commitFree", sys_.commit_free}, {"loaded", tabs.LiveCount()}, {"tabs", tabs.tabs().size()}});
}

json MemManager::Snapshot() {
  auto cfg = Config();
  return {{"system", {{"totalPhys", sys_.total_phys}, {"availPhys", sys_.avail_phys}, {"commitTotal", sys_.commit_total},
                      {"commitLimit", sys_.commit_limit}, {"commitFree", sys_.commit_free}, {"memoryLoad", sys_.memory_load_pct},
                      {"cpu", sys_.cpu_pct}}},
          {"pressure", pressure_},
          {"totals", {{"privateBytes", total_private_}, {"workingSet", total_ws_}, {"processes", processes_.size()},
                      {"freezes", freezes_}, {"discards", discards_}}},
          {"processes", processes_},
          {"tabs", Core::Get()->tabs().ToJson()["tabs"]},
          {"config", {{"enabled", cfg.enabled}, {"freezeAfter", cfg.freeze_after_sec}, {"discardAfter", cfg.discard_after_sec},
                      {"maxLoaded", cfg.max_loaded_tabs}, {"lowAvailPhys", cfg.low_avail_phys}, {"criticalAvailPhys", cfg.critical_avail_phys},
                      {"lowCommitFree", cfg.low_commit_free}, {"criticalCommitFree", cfg.critical_commit_free}}}};
}

}  // namespace rbapp
