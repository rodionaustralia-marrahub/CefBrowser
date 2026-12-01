#include "core.h"

#include "cache_engine.h"
#include "client.h"
#include "include/cef_request_context_handler.h"
#include "common/util.h"
#include "downloads.h"
#include "ipc.h"
#include "media/buffer_policy.h"
#include "mem_manager.h"
#include "net_controller.h"
#include "scheme.h"
#include "store/db.h"
#include "store/settings.h"
#include "updater.h"
#include "ui_config.h"
#include "window.h"

namespace rbapp {

Core* Core::Get() {
  static Core* core = new Core;  // lives for the whole process
  return core;
}

Core::Core() = default;
Core::~Core() = default;

// Runs inside CefInitialize, before any module exists: only reads settings.json.
void Core::ApplyEarlySwitches(CefRefPtr<CefCommandLine> cl) {
  rb::store::Settings s;
  s.Open(GetPaths().profile_dir);
  // MSE SourceBuffer limits are process-wide Chromium switches, so the buffering mode is applied at start.
  rb::media::Budget b = rb::media::ComputeBudget(CacheEngine::ModeFromString(s.Get<std::string>("media.buffer_mode")), {}, {}, {});
  if (b.mse_video_mb != 150) cl->AppendSwitchWithValue("mse-video-buffer-size-limit-mb", std::to_string(b.mse_video_mb));
  if (b.mse_audio_mb != 12) cl->AppendSwitchWithValue("mse-audio-buffer-size-limit-mb", std::to_string(b.mse_audio_mb));
  // HTTP/3 (QUIC, UDP) cannot go through the local SOCKS/HTTP proxy path: off while a proxy mode is configured.
  if (s.Get<std::string>("net.mode") == "proxy") cl->AppendSwitch("disable-quic");
  rb::Log("app", "early switches: mse video " + std::to_string(b.mse_video_mb) + " MB, audio " + std::to_string(b.mse_audio_mb) + " MB, net.mode=" +
                     s.Get<std::string>("net.mode"));
}

void Core::PostStore(std::function<void()> fn) {
  if (CefRefPtr<CefTaskRunner> r = store_runner_) r->PostTask(new FnTask(std::move(fn)));
}

CefRefPtr<CefRequestContext> Core::context(bool priv) {
  if (!priv) return CefRequestContext::GetGlobalContext();
  if (!private_context_) {
    // Empty cache path = in-memory (off-the-record) context shared by all private tabs.
    CefRequestContextSettings s;
    private_context_ = CefRequestContext::CreateContext(s, nullptr);
    RegisterSchemes(private_context_);
    if (net_) net_->ApplyTo(private_context_);
  }
  return private_context_;
}

void Core::Start() {
  auto& p = GetPaths();
  std::string err;
  settings_ = std::make_unique<rb::store::Settings>();
  if (!settings_->Open(p.profile_dir, &err)) rb::Log("app", "settings: " + err);
  db_ = std::make_unique<rb::store::ProfileDb>();
  if (!db_->Open(p.profile_dir, &err)) rb::Log("app", "profile db: " + err);
  store_thread_ = CefThread::CreateThread("rb-store");
  store_runner_ = store_thread_->GetTaskRunner();

  CefMessageRouterConfig config;
  router_ = CefMessageRouterBrowserSide::Create(config);
  ipc_ = std::make_unique<Ipc>();
  router_->AddHandler(ipc_.get(), false);
  tab_client_ = CreateTabClient();
  ui_client_ = CreateUiClient();
  RegisterSchemes(CefRequestContext::GetGlobalContext());

  downloads_ = std::make_unique<Downloads>();
  cache_ = std::make_unique<CacheEngine>();
  cache_->Start();
  net_ = std::make_unique<NetController>();
  net_->Start();  // network mode is in force before the first tab is created
  mem_ = std::make_unique<MemManager>();
  mem_->Start();
  updater_ = std::make_unique<Updater>();

  settings_->Subscribe("ui.", [this](std::string_view path, const json& value) {
    std::string pth(path);
    json v = value;
    PostUI([this, pth, v] {
      if (pth == "ui.tab_layout" && ui_) {
        // The old switch is now a shortcut for a layout edit: tabs go to a left bar or back to the top.
        json c = ui_->config();
        for (auto& [zone, entries] : c["zones"].items())
          for (auto& e : entries)
            if (e.contains("items")) {
              json keep = json::array();
              for (auto& i : e["items"])
                if (i != "tabs" && i != "newtab") keep.push_back(i);
              e["items"] = keep;
            }
        json bar = {{"id", "tabs-bar"}, {"kind", "bar"}, {"autohide", false}, {"size", 240}, {"items", {"tabs", "newtab"}}};
        if (v == "vertical") c["zones"]["left"].insert(c["zones"]["left"].begin(), bar);
        else if (c["zones"]["top"].empty()) c["zones"]["top"].push_back(bar);
        else {
          auto& items = c["zones"]["top"][0]["items"];
          items.insert(items.begin(), "newtab");
          items.insert(items.begin(), "tabs");
        }
        std::vector<std::string> issues;
        ui_->Set(c, &issues);
      }
      Emit("settings", {{"path", pth}, {"value", v}});
    });
  });

  ui_ = std::make_unique<UiConfig>();
  ui_->Start(ipc_.get());  // layout and accelerators exist before the shell asks for them
  RegisterWmIpc(ipc_.get());

  window_ = new Window;
  window_->Create();

  CefRefPtr<CefCommandLine> cl = CefCommandLine::GetGlobalCommandLine();
  std::vector<CefString> args;
  cl->GetArguments(args);
  std::vector<std::string> urls;
  for (auto& a : args) urls.push_back(a.ToString());
  RestoreSession(urls);
  if (settings_->Get<bool>("update.auto_check") && !settings_->Get<std::string>("update.manifest_url").empty())
    PostUIDelayed([this] { if (!shutting_down_) updater_->Check(nullptr); }, 20000);
}

void Core::RestoreSession(const std::vector<std::string>& cmd_urls) {
  bool any = false;
  if (settings_->Get<bool>("ui.restore_session")) {
    auto snap = db_->LoadSession();
    if (snap && !snap->windows.empty()) {
      auto& w = snap->windows[0];
      std::vector<int64_t> ids(w.tabs.size(), 0);  // session index -> tab id, for the workspace snapshot
      int64_t active = 0;
      for (size_t i = 0; i < w.tabs.size(); ++i) {
        auto& st = w.tabs[i];
        if (st.url.empty()) continue;
        NewTabOptions o;
        o.background = true;
        o.lazy = true;  // only the active tab gets a renderer; the rest load on first activation
        o.pinned = st.pinned;
        o.protect = st.protected_;
        o.title = st.title;
        Tab* t = tabs_.Create(st.url, o);
        t->favicon = st.favicon_url;
        t->scroll_y = static_cast<int64_t>(st.scroll_y);
        t->last_active_ms = st.last_active_ms;
        for (auto& h : st.history) t->nav.push_back({h.url, h.title});
        t->nav_index = st.current_index;
        ids[i] = t->id;
        if (static_cast<int>(i) == w.active_tab_index) active = t->id;
        any = true;
      }
      // Workspaces and panes first, so that only the panes that will be visible get a renderer.
      if (auto wm = db_->GetKv("ui.wm")) tabs_.RestoreWm(json::parse(*wm, nullptr, false), ids);
      if (any) {
        if (active) tabs_.Activate(active);
        else if (tabs_.ws().panes.empty()) tabs_.Activate(tabs_.tabs().front()->id);
        else tabs_.Sync();
      }
    }
  }
  for (auto& u : cmd_urls) {
    tabs_.Create(ResolveInput(u));
    any = true;
  }
  if (!any) tabs_.Create(ResolveInput(settings_->Get<std::string>("ui.homepage")));
}

void Core::OnRelaunch(const std::vector<std::string>& urls) {
  if (shutting_down_) return;
  for (auto& u : urls) tabs_.Create(ResolveInput(u));
  if (urls.empty()) tabs_.Create("rb://app/home.html");
  if (window_ && window_->window()) {
    if (window_->window()->IsMinimized()) window_->window()->Restore();
    window_->window()->Activate();
  }
}

// Tab state is read on the UI thread; the snapshot itself is plain data.
static rb::store::SessionSnapshot BuildSnapshot(TabManager& tabs, bool vertical) {
  rb::store::SessionSnapshot snap;
  rb::store::SessionWindow w;
  w.tab_layout = vertical ? "vertical" : "horizontal";
  for (auto& t : tabs.tabs()) {
    if (t->priv) continue;  // private tabs never reach the disk
    std::string url = t->failed_url.empty() ? t->url : t->failed_url;
    if (url.empty() || rb::StartsWith(url, "data:")) continue;
    rb::store::SessionTab st;
    st.url = url;
    st.title = t->title;
    st.favicon_url = t->favicon;
    st.pinned = t->pinned;
    st.protected_ = t->protect;
    st.last_active_ms = t->last_active_ms;
    st.scroll_y = static_cast<double>(t->scroll_y);
    for (auto& n : t->nav) st.history.push_back({n.first, n.second});
    st.current_index = t->nav_index;
    if (t->id == tabs.active_id()) w.active_tab_index = static_cast<int>(w.tabs.size());
    w.tabs.push_back(std::move(st));
  }
  snap.windows.push_back(std::move(w));
  return snap;
}

void Core::SaveSessionNow() {
  if (!db_) return;
  std::string err;
  if (!db_->SaveSession(BuildSnapshot(tabs_, window_ && window_->vertical()), &err)) rb::Log("session", "save failed: " + err);
  db_->SetKv("ui.wm", tabs_.WmSnapshot().dump());
}

void Core::SaveSessionSoon() {
  if (cache_) cache_->SyncTabs();
  if (session_save_pending_ || shutting_down_) return;
  session_save_pending_ = true;
  PostUIDelayed([this] {
    session_save_pending_ = false;
    if (shutting_down_) return;
    auto snap = BuildSnapshot(tabs_, window_ && window_->vertical());
    std::string wm = tabs_.WmSnapshot().dump();
    PostStore([this, snap, wm] {
      std::string err;
      if (!db_->SaveSession(snap, &err)) rb::Log("session", "save failed: " + err);
      db_->SetKv("ui.wm", wm);
    });
  }, 2000);
}
void Core::RegisterUiBrowser(CefRefPtr<CefBrowser> b) { ui_browsers_.push_back(b); }

void Core::UnregisterUiBrowser(CefRefPtr<CefBrowser> b) {
  ui_browsers_.erase(std::remove_if(ui_browsers_.begin(), ui_browsers_.end(), [&](auto& x) { return x->IsSame(b); }), ui_browsers_.end());
  if (shutting_down_) OnAllBrowsersClosed();
}

void Core::BeginShutdown() {
  if (shutting_down_) return;
  SaveSessionNow();  // before any tab disappears
  shutting_down_ = true;
  rb::Log("app", "shutdown requested, tabs=" + std::to_string(tabs_.tabs().size()));
  if (mem_) mem_->Stop();
  if (cache_) cache_->StopPrefetch();
  if (net_) net_->BeginShutdown();
  tabs_.CloseAllForShutdown();
  if (window_) window_->DestroyShell();
  OnAllBrowsersClosed();
}

void Core::OnAllBrowsersClosed() {
  if (!shutting_down_ || !tabs_.AllClosed() || !ui_browsers_.empty()) return;
  if (window_) window_->ForceClose();
}

void Core::Stop() {
  if (net_) net_->Stop();
  if (cache_) cache_->Stop();
  if (store_thread_) store_thread_->Stop();  // drains pending writes
  store_runner_ = nullptr;
  store_thread_ = nullptr;
  if (db_) db_->Close();
  router_ = nullptr;
  tab_client_ = ui_client_ = nullptr;
  private_context_ = nullptr;
}

void Core::Emit(const std::string& name, const json& data) {
  if (!CefCurrentlyOn(TID_UI)) {
    PostUI([this, name, data] { Emit(name, data); });
    return;
  }
  if (shutting_down_) return;
  std::string js = "window.__rbEvent&&__rbEvent(" + json(name).dump() + "," + data.dump(-1, ' ', true, json::error_handler_t::replace) + ")";
  for (auto& b : ui_browsers_) b->GetMainFrame()->ExecuteJavaScript(js, "rb://app/event", 0);
  for (auto& t : tabs_.tabs())
    if (t->browser && IsInternalUrl(t->url)) t->browser->GetMainFrame()->ExecuteJavaScript(js, "rb://app/event", 0);
}

}  // namespace rbapp
