#include <algorithm>
#include <regex>

#include "common/util.h"
#include "core.h"
#include "mem_manager.h"
#include "store/settings.h"
#include "window.h"

namespace rbapp {

namespace {
const char* kPages[] = {"home", "history", "bookmarks", "downloads", "settings", "resources", "mediagallery", "proxyhead", "about"};
}

std::string AboutToInternal(const std::string& url) {
  if (!rb::StartsWith(url, "about:")) return {};
  std::string rest = url.substr(6);
  std::string name = rest.substr(0, rest.find_first_of("?#"));
  for (auto* p : kPages)
    if (name == p) return std::string("rb://app/") + p + ".html" + rest.substr(name.size());
  return {};
}

std::string InternalToAbout(const std::string& url) {
  const std::string prefix = "rb://app/";
  if (!rb::StartsWith(url, prefix)) return url;
  std::string rest = url.substr(prefix.size());
  auto dot = rest.find(".html");
  if (dot == std::string::npos) return url;
  return "about:" + rest.substr(0, dot) + rest.substr(dot + 5);
}

bool IsInternalUrl(const std::string& url) { return rb::StartsWith(url, "rb://"); }

std::string Core::ResolveInput(const std::string& raw) {
  std::string in = rb::Trim(raw);
  if (in.empty()) return "rb://app/home.html";
  if (auto internal = AboutToInternal(in); !internal.empty()) return internal;
  static const std::regex scheme(R"(^[A-Za-z][A-Za-z0-9+.\-]*:)");
  static const std::regex host_port(R"(^[^\s/:]+:\d{1,5}(/.*)?$)");
  static const std::regex local(R"(^(localhost|\d{1,3}(\.\d{1,3}){3}|\[[0-9A-Fa-f:]+\])(:\d+)?(/.*)?$)");
  if (std::regex_search(in, local)) return "http://" + in;
  if (std::regex_search(in, host_port)) return "https://" + in;
  if (std::regex_search(in, scheme)) return in;
  bool looks_like_host = in.find(' ') == std::string::npos && in.find('.') != std::string::npos && in.back() != '.';
  if (looks_like_host) return "https://" + in;
  std::string tpl = settings().Get<std::string>("ui.search_template");
  auto pos = tpl.find("%s");
  return pos == std::string::npos ? tpl : tpl.replace(pos, 2, rb::UrlEncode(in));
}

Tab* TabManager::ById(int64_t id) {
  for (auto& t : tabs_)
    if (t->id == id) return t.get();
  return nullptr;
}

Tab* TabManager::ByBrowser(CefRefPtr<CefBrowser> browser) {
  if (!browser) return nullptr;
  for (auto& t : tabs_)
    if (t->browser && t->browser->IsSame(browser)) return t.get();
  return nullptr;
}

int TabManager::LiveCount() const {
  int n = 0;
  for (auto& t : tabs_) n += t->browser ? 1 : 0;
  return n;
}

void TabManager::AttachView(Tab* tab) {
  Window* w = Core::Get()->window();
  CefBrowserSettings bs;
  tab->allow_internal_nav = IsInternalUrl(tab->url);
  tab->discarded = false;
  tab->loading = true;
  tab->view = CefBrowserView::CreateBrowserView(Core::Get()->tab_client(), tab->url, bs, nullptr, Core::Get()->context(tab->priv), w->tab_delegate());
  tab->view->SetID(static_cast<int>(tab->id));
  w->content()->AddChildView(tab->view);
  tab->view->SetVisible(false);  // Window::Relayout shows the panes
}

Tab* TabManager::Create(const std::string& url, const NewTabOptions& o) {
  auto owned = std::make_unique<Tab>();
  Tab* tab = owned.get();
  tab->id = next_id_++;
  tab->url = url;
  tab->title = o.title;
  tab->priv = o.priv;
  tab->pinned = o.pinned;
  tab->protect = o.protect;
  tab->last_active_ms = rb::NowMs();
  tab->ws = current_ws_;
  int index = o.index;
  if (index < 0 && o.opener) {
    for (size_t i = 0; i < tabs_.size(); ++i)
      if (tabs_[i]->id == o.opener) {
        index = static_cast<int>(i) + 1;
        tab->ws = tabs_[i]->ws;
      }
  }
  if (index < 0 || index > static_cast<int>(tabs_.size())) index = static_cast<int>(tabs_.size());
  tabs_.insert(tabs_.begin() + index, std::move(owned));
  if (o.lazy) {
    tab->discarded = true;
    tab->state = "discarded";
    tab->reason = "restored lazily";
  } else {
    AttachView(tab);
  }
  if (!o.background) Activate(tab->id);
  Changed();
  return tab;
}

Tab* TabManager::AdoptPopup(CefRefPtr<CefBrowserView> view, int64_t opener_id) {
  auto owned = std::make_unique<Tab>();
  Tab* tab = owned.get();
  tab->id = next_id_++;
  tab->view = view;
  tab->last_active_ms = rb::NowMs();
  Tab* opener = ById(opener_id);
  if (opener) tab->priv = opener->priv;
  tab->ws = opener ? opener->ws : current_ws_;
  int index = static_cast<int>(tabs_.size());
  for (size_t i = 0; i < tabs_.size(); ++i)
    if (tabs_[i]->id == opener_id) index = static_cast<int>(i) + 1;
  tabs_.insert(tabs_.begin() + index, std::move(owned));
  view->SetID(static_cast<int>(tab->id));
  Core::Get()->window()->content()->AddChildView(view);
  if (view->GetBrowser()) OnBrowserCreated(tab, view->GetBrowser());
  Activate(tab->id);
  return tab;
}

// In CEF Views a browser hosted by a BrowserView goes away with its view. (CloseBrowser alone would
// ask the top-level window to close.) The tab pointer may be gone when this returns.
void TabManager::DestroyView(int64_t id) {
  Tab* tab = ById(id);
  if (!tab || !tab->view) return;
  CefRefPtr<CefBrowserView> view = tab->view;
  tab->view = nullptr;
  if (auto* w = Core::Get()->window(); w && w->content()) w->content()->RemoveChildView(view);
}

void TabManager::OnBrowserCreated(Tab* tab, CefRefPtr<CefBrowser> browser) {
  tab->browser = browser;
  if (tab->muted) browser->GetHost()->SetAudioMuted(true);
  if (tab->closing) {
    DestroyView(tab->id);
    return;
  }
  Changed();
}

void TabManager::Activate(int64_t id) {
  Tab* tab = ById(id);
  if (!tab) return;
  int64_t now = rb::NowMs();
  if (Tab* prev = Active(); prev && prev != tab) prev->last_active_ms = now;
  current_ws_ = tab->ws;
  Workspace& w = ws();
  // Already a pane: focus it. Otherwise it replaces the focused pane (in single mode, the only one).
  auto it = std::find(w.panes.begin(), w.panes.end(), id);
  if (it != w.panes.end()) {
    w.focus = static_cast<int>(it - w.panes.begin());
  } else if (w.panes.empty()) {
    w.panes = {id};
    w.focus = 0;
  } else {
    w.focus = std::clamp(w.focus, 0, static_cast<int>(w.panes.size()) - 1);
    w.panes[w.focus] = id;
  }
  tab->last_active_ms = now;
  Sync();
  if (tab->view) tab->view->RequestFocus();
  Changed();
}

void TabManager::EnsureLoaded(Tab* tab) {
  if (!tab || tab->view) return;
  rb::Log("tabs", "restore tab " + std::to_string(tab->id) + " " + rb::UrlHost(tab->url));
  AttachView(tab);
}

void TabManager::Navigate(int64_t id, const std::string& input) {
  Tab* tab = ById(id);
  if (!tab) return;
  std::string url = Core::Get()->ResolveInput(input);
  tab->allow_internal_nav = IsInternalUrl(url);
  tab->failed_url.clear();
  if (!tab->browser) {
    if (tab->view) return;  // browser is still being created; ignore the racing navigation
    tab->url = url;
    EnsureLoaded(tab);
  } else {
    tab->browser->GetMainFrame()->LoadURL(url);
  }
  Changed();
}

void TabManager::Close(int64_t id) {
  Tab* tab = ById(id);
  if (!tab) return;
  if (!tab->priv && !tab->url.empty()) {
    closed_.push_back({tab->url, tab->title});
    if (closed_.size() > 25) closed_.pop_front();
  }
  if (IsVisible(id)) {
    Workspace& w = ws();
    if (w.panes.size() > 1) {
      // other panes stay: this one just goes away
      w.panes.erase(std::remove(w.panes.begin(), w.panes.end(), id), w.panes.end());
      w.focus = (std::min)(w.focus, static_cast<int>(w.panes.size()) - 1);
    } else {
      // pick the neighbour inside the workspace before the tab disappears
      int64_t next = 0;
      bool seen = false;
      for (auto& t : tabs_) {
        if (t->id == id) { seen = true; continue; }
        if (t->ws != tab->ws || t->closing) continue;
        if (!seen) next = t->id;        // the previous one, unless a following one exists
        else { next = t->id; break; }
      }
      w.panes.clear();
      if (next) w.panes.push_back(next);
      w.focus = 0;
    }
    tab->closing = true;
    Sync();
    tab->closing = false;
  }
  if (tab->browser) {
    tab->closing = true;
    tab->browser->GetHost()->CloseBrowser(false);
  } else if (tab->view) {
    tab->closing = true;  // closed as soon as its browser exists
  } else {
    RemoveTab(id);
  }
}

void TabManager::RemoveTab(int64_t id) {
  tabs_.erase(std::remove_if(tabs_.begin(), tabs_.end(), [&](auto& t) { return t->id == id; }), tabs_.end());
  if (Core::Get()->shutting_down()) return;
  bool any = false;
  for (auto& t : tabs_) any = any || (t->ws == current_ws_ && !t->closing);
  if (!any) {
    Create("rb://app/home.html");  // the current workspace never stays empty
    return;
  }
  Sync();
  Changed();
}

void TabManager::OnBrowserClosed(CefRefPtr<CefBrowser> browser) {
  Tab* tab = ByBrowser(browser);
  if (!tab) return;
  if (tab->view) {
    CefRefPtr<CefBrowserView> view = tab->view;
    tab->view = nullptr;
    if (auto* w = Core::Get()->window(); w && w->content()) w->content()->RemoveChildView(view);
  }
  tab->browser = nullptr;
  tab->pid = 0;
  tab->pids.clear();
  tab->private_bytes = tab->working_set = tab->gpu_bytes = 0;
  tab->cpu_pct = 0;
  tab->loading = false;
  tab->frozen = false;
  tab->playing = tab->audible = tab->dirty_form = tab->webrtc = tab->capturing = false;
  if (tab->discarding && !Core::Get()->shutting_down()) {
    tab->discarding = false;
    tab->discarded = true;
    tab->state = "discarded";
    Changed();
  } else {
    int64_t id = tab->id;
    if (Core::Get()->shutting_down()) {
      tabs_.erase(std::remove_if(tabs_.begin(), tabs_.end(), [&](auto& t) { return t->id == id; }), tabs_.end());
    } else {
      RemoveTab(id);
    }
  }
  if (Core::Get()->shutting_down() && AllClosed()) Core::Get()->OnAllBrowsersClosed();
}

void TabManager::Discard(int64_t id, const std::string& reason) {
  Tab* tab = ById(id);
  if (!tab || !tab->browser || IsVisible(id) || tab->discarding) return;
  tab->discarding = true;
  tab->reason = reason;
  rb::Log("mem", "discard tab " + std::to_string(id) + ": " + reason);
  DestroyView(id);
}

void TabManager::SetFrozen(int64_t id, bool frozen, const std::string& reason) {
  Tab* tab = ById(id);
  if (!tab || !tab->browser || tab->frozen == frozen) return;
  CefRefPtr<CefDictionaryValue> params = CefDictionaryValue::Create();
  params->SetString("state", frozen ? "frozen" : "active");
  tab->browser->GetHost()->ExecuteDevToolsMethod(0, "Page.setWebLifecycleState", params);
  tab->frozen = frozen;
  tab->reason = reason;
  Changed();
}

void TabManager::Move(int64_t id, int index) {
  for (size_t i = 0; i < tabs_.size(); ++i) {
    if (tabs_[i]->id != id) continue;
    auto t = std::move(tabs_[i]);
    tabs_.erase(tabs_.begin() + i);
    index = std::clamp(index, 0, static_cast<int>(tabs_.size()));
    tabs_.insert(tabs_.begin() + index, std::move(t));
    Changed();
    return;
  }
}

void TabManager::ReopenClosed() {
  if (closed_.empty()) return;
  auto c = closed_.back();
  closed_.pop_back();
  NewTabOptions o;
  o.title = c.second;
  Create(c.first, o);
}

void TabManager::CloseAllForShutdown() {
  std::vector<int64_t> ids;
  for (auto& t : tabs_) ids.push_back(t->id);
  for (auto id : ids) DestroyView(id);
}

bool TabManager::AllClosed() const {
  for (auto& t : tabs_)
    if (t->browser || t->view) return false;
  return true;
}

json TabManager::TabJson(const Tab& t) const {
  return {{"id", t.id},           {"url", InternalToAbout(t.failed_url.empty() ? t.url : t.failed_url)},
          {"title", t.title},     {"favicon", t.favicon},
          {"loading", t.loading}, {"progress", t.progress},
          {"canBack", t.can_back}, {"canFwd", t.can_fwd},
          {"pinned", t.pinned},   {"protect", t.protect},
          {"private", t.priv},    {"muted", t.muted},
          {"discarded", t.discarded}, {"frozen", t.frozen},
          {"active", t.id == active_id_}, {"internal", IsInternalUrl(t.url)},
          {"state", t.state},     {"reason", t.reason},
          {"playing", t.playing}, {"audible", t.audible},
          {"dirty", t.dirty_form}, {"webrtc", t.webrtc}, {"capturing", t.capturing},
          {"downloads", t.downloads}, {"pid", t.pid},
          {"privateBytes", t.private_bytes}, {"workingSet", t.working_set},
          {"gpuBytes", t.gpu_bytes}, {"cpu", t.cpu_pct},
          {"lastActive", t.last_active_ms},
          {"ws", t.ws}, {"visible", IsVisible(t.id)}};
}

json TabManager::ToJson() const {
  json arr = json::array();
  for (auto& t : tabs_) arr.push_back(TabJson(*t));
  return {{"tabs", arr}, {"active", active_id_}, {"ws", current_ws_}};
}

void TabManager::Changed() {
  Core::Get()->SaveSessionSoon();
  if (change_pending_) return;
  change_pending_ = true;
  PostUIDelayed([this] {
    change_pending_ = false;
    if (!Core::Get()->shutting_down()) Core::Get()->Emit("tabs", ToJson());
  }, 30);
}

}  // namespace rbapp
