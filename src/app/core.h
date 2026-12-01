// Browser-process core: one lifecycle, one settings system, one diagnostics log for all modules.
#pragma once
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "base.h"
#include "include/cef_browser.h"
#include "include/cef_command_line.h"
#include "include/cef_request_context.h"
#include "include/views/cef_browser_view.h"
#include "include/views/cef_window.h"
#include "include/wrapper/cef_message_router.h"

namespace rb::store { class Settings; class ProfileDb; }

namespace rbapp {

class Window;
class Ipc;
class MemManager;
class CacheEngine;
class NetController;
class Downloads;
class Updater;
class UiConfig;

struct Tab {
  int64_t id = 0;
  std::string url;        // real URL (rb://app/... for internal pages)
  std::string title;
  std::string favicon;
  bool loading = false, can_back = false, can_fwd = false;
  double progress = 0;
  bool pinned = false;    // pinned in the strip
  bool protect = false;   // user: never freeze/discard
  bool priv = false;      // private (off-the-record) tab
  bool muted = false;
  bool discarded = false; // no live renderer; restored on activation
  bool frozen = false;    // page lifecycle frozen through DevTools
  bool closing = false, discarding = false;
  bool allow_internal_nav = false;
  std::string failed_url; // set while an error page is shown
  int64_t last_active_ms = 0;
  int64_t scroll_y = 0;
  // activity facts (Memory Manager)
  uint32_t pid = 0;
  bool playing = false, audible = false, dirty_form = false, webrtc = false, capturing = false;
  int downloads = 0;
  bool post_page = false;  // current page is the result of a form POST: a reload could not bring it back
  int probe_seq = 0, probe_flags_accum = 0;
  std::set<uint32_t> pids;  // renderer processes seen for this tab (main frame + OOPIFs)
  // last metrics sample
  int64_t private_bytes = 0, working_set = 0, gpu_bytes = 0;
  double cpu_pct = 0;
  std::string state = "background", reason;
  // navigation list captured for session restore / discard
  std::vector<std::pair<std::string, std::string>> nav;
  int nav_index = -1;

  int ws = 1;  // workspace the tab belongs to

  CefRefPtr<CefBrowserView> view;
  CefRefPtr<CefBrowser> browser;
};

// A workspace owns its tabs and shows some of them as panes. A tab in the strip and a pane are
// the same Browser Entity (Tab) with the same view: tiling only changes bounds and visibility.
struct Workspace {
  int id = 1;
  std::string name;
  std::string mode = "single";  // rb::ui::Mode name
  double ratio = 0.5;
  std::vector<int64_t> panes;   // visible tab ids, in tiling order
  int focus = 0;                // index into panes; panes[focus] is the active tab
};

struct NewTabOptions {
  bool background = false;
  bool priv = false;
  bool lazy = false;  // create discarded; load on first activation (session restore)
  bool pinned = false;
  bool protect = false;
  int index = -1;
  std::string title;
  int64_t opener = 0;
};

class TabManager {
 public:
  Tab* Create(const std::string& url, const NewTabOptions& opts = {});
  Tab* AdoptPopup(CefRefPtr<CefBrowserView> view, int64_t opener);
  void Close(int64_t id);
  void Activate(int64_t id);
  void Move(int64_t id, int index);
  void Navigate(int64_t id, const std::string& input);
  void Discard(int64_t id, const std::string& reason);
  void SetFrozen(int64_t id, bool frozen, const std::string& reason);
  void EnsureLoaded(Tab* tab);
  // Destroys the tab's BrowserView; CEF then destroys the browser (OnBeforeClose follows).
  void DestroyView(int64_t id);
  void ReopenClosed();

  Tab* ById(int64_t id);
  Tab* ByBrowser(CefRefPtr<CefBrowser> browser);
  Tab* Active() { return ById(active_id_); }
  int64_t active_id() const { return active_id_; }
  std::vector<std::unique_ptr<Tab>>& tabs() { return tabs_; }
  int LiveCount() const;

  void OnBrowserCreated(Tab* tab, CefRefPtr<CefBrowser> browser);
  void OnBrowserClosed(CefRefPtr<CefBrowser> browser);
  void CloseAllForShutdown();
  bool AllClosed() const;

  json TabJson(const Tab& t) const;
  json ToJson() const;
  void Changed();  // debounced "tabs" event + session save

  // ---- Window Manager / workspaces (wm.cc)
  bool IsVisible(int64_t id) const;  // shown in a pane of the current workspace
  Workspace& ws();
  const std::vector<Workspace>& workspaces() const { return workspaces_; }
  int gap() const { return gap_; }
  bool headers() const { return headers_; }
  void SetWm(const json& args);       // {mode?, ratio?, gap?, headers?}
  void Place(int64_t tab, int slot);  // slot == pane count appends
  void Swap(int a, int b);
  void Focus(int slot);
  void RemovePane(int slot);
  int AddWorkspace(const std::string& name);
  void RemoveWorkspace(int id);
  void RenameWorkspace(int id, const std::string& name);
  void SwitchWorkspace(int id);
  void MoveTab(int64_t tab, int ws);
  void Step(int delta);               // next/previous tab inside the workspace
  json WmSnapshot() const;            // for the session
  void RestoreWm(const json& snap, const std::vector<int64_t>& restored_ids);
  void Sync();                        // normalises panes, loads visible tabs, relayouts, emits

 private:
  void AttachView(Tab* tab);
  void RemoveTab(int64_t id);
  Workspace* FindWs(int id);
  std::vector<Workspace> workspaces_{Workspace{1, "Основное"}};
  int current_ws_ = 1, next_ws_ = 2;
  int gap_ = 6;
  bool headers_ = true;
  std::vector<std::unique_ptr<Tab>> tabs_;
  std::deque<std::pair<std::string, std::string>> closed_;  // url, title
  int64_t active_id_ = 0;
  int64_t next_id_ = 1;
  bool change_pending_ = false;
};

class Core {
 public:
  static Core* Get();
  static void ApplyEarlySwitches(CefRefPtr<CefCommandLine> cl);

  void Start();  // UI thread, after CEF context init
  void Stop();   // after the message loop ended
  void OnRelaunch(const std::vector<std::string>& urls);
  void BeginShutdown();
  void OnAllBrowsersClosed();
  bool shutting_down() const { return shutting_down_; }

  // Emit an event to the shell UI and every open internal page.
  void Emit(const std::string& name, const json& data);
  // Run blocking work (SQLite, cache files) off the UI thread.
  void PostStore(std::function<void()> fn);

  TabManager& tabs() { return tabs_; }
  Window* window() { return window_.get(); }
  rb::store::Settings& settings() { return *settings_; }
  rb::store::ProfileDb& db() { return *db_; }
  Ipc* ipc() { return ipc_.get(); }
  MemManager* mem() { return mem_.get(); }
  CacheEngine* cache() { return cache_.get(); }
  NetController* net() { return net_.get(); }
  Downloads* downloads() { return downloads_.get(); }
  Updater* updater() { return updater_.get(); }
  UiConfig* ui() { return ui_.get(); }
  CefRefPtr<CefMessageRouterBrowserSide> router() { return router_; }
  CefRefPtr<CefRequestContext> context(bool priv);
  CefRefPtr<CefClient> tab_client() { return tab_client_; }
  CefRefPtr<CefClient> ui_client() { return ui_client_; }

  std::string ResolveInput(const std::string& input);  // address bar text -> URL
  void SaveSessionSoon();
  void SaveSessionNow();
  void RegisterUiBrowser(CefRefPtr<CefBrowser> b);
  void UnregisterUiBrowser(CefRefPtr<CefBrowser> b);
  int ui_browser_count() const { return (int)ui_browsers_.size(); }

 private:
  Core();
  ~Core();
  void RestoreSession(const std::vector<std::string>& cmd_urls);

  TabManager tabs_;
  CefRefPtr<Window> window_;
  std::unique_ptr<rb::store::Settings> settings_;
  std::unique_ptr<rb::store::ProfileDb> db_;
  std::unique_ptr<Ipc> ipc_;
  std::unique_ptr<MemManager> mem_;
  std::unique_ptr<CacheEngine> cache_;
  std::unique_ptr<NetController> net_;
  std::unique_ptr<Downloads> downloads_;
  std::unique_ptr<Updater> updater_;
  std::unique_ptr<UiConfig> ui_;
  CefRefPtr<CefMessageRouterBrowserSide> router_;
  CefRefPtr<CefRequestContext> private_context_;
  CefRefPtr<CefClient> tab_client_, ui_client_;
  CefRefPtr<CefThread> store_thread_;
  CefRefPtr<CefTaskRunner> store_runner_;
  std::vector<CefRefPtr<CefBrowser>> ui_browsers_;
  bool shutting_down_ = false;
  bool session_save_pending_ = false;
};

}  // namespace rbapp
