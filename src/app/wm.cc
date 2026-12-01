// Window Manager and workspaces: which tabs are visible as panes. Geometry is rb::ui::Tile,
// placement of the views is Window::Relayout; this file only keeps the model consistent.
#include <algorithm>

#include "common/util.h"
#include "core.h"
#include "ipc.h"
#include "ui/tiling.h"
#include "window.h"

namespace rbapp {

namespace {
const int kMaxWorkspaces = 8;

template <class V, class T>
bool Has(const V& v, const T& x) { return std::find(v.begin(), v.end(), x) != v.end(); }

// Same filter as the session snapshot: only these tabs have a stable index on disk.
bool Persisted(const Tab& t) {
  const std::string& url = t.failed_url.empty() ? t.url : t.failed_url;
  return !t.priv && !url.empty() && !rb::StartsWith(url, "data:");
}
}  // namespace

Workspace* TabManager::FindWs(int id) {
  for (auto& w : workspaces_)
    if (w.id == id) return &w;
  return nullptr;
}

Workspace& TabManager::ws() {
  if (Workspace* w = FindWs(current_ws_)) return *w;
  current_ws_ = workspaces_.front().id;
  return workspaces_.front();
}

bool TabManager::IsVisible(int64_t id) const {
  for (auto& w : workspaces_)
    if (w.id == current_ws_) return Has(w.panes, id);
  return false;
}

void TabManager::Sync() {
  Workspace& w = ws();
  const int64_t focused = w.focus >= 0 && w.focus < static_cast<int>(w.panes.size()) ? w.panes[w.focus] : 0;
  std::vector<int64_t> keep;
  for (auto id : w.panes) {
    Tab* t = ById(id);
    if (t && t->ws == w.id && !t->closing && !Has(keep, id)) keep.push_back(id);
  }
  const size_t limit = static_cast<size_t>(rb::ui::MaxPanes(rb::ui::ModeFromName(w.mode)));
  if (keep.size() > limit) {
    // the focused pane survives a shrink (e.g. grid -> single)
    if (auto it = std::find(keep.begin(), keep.end(), focused); it != keep.end() && static_cast<size_t>(it - keep.begin()) >= limit)
      std::swap(keep[limit - 1], *it);
    keep.resize(limit);
  }
  if (keep.empty()) {
    Tab* best = nullptr;  // most recently used tab of the workspace
    for (auto& t : tabs_)
      if (t->ws == w.id && !t->closing && (!best || t->last_active_ms > best->last_active_ms)) best = t.get();
    if (best) keep.push_back(best->id);
  }
  w.panes = keep;
  auto it = std::find(w.panes.begin(), w.panes.end(), focused);
  w.focus = it != w.panes.end() ? static_cast<int>(it - w.panes.begin()) : (std::min)((std::max)(w.focus, 0), (std::max)(0, static_cast<int>(w.panes.size()) - 1));
  active_id_ = w.panes.empty() ? 0 : w.panes[w.focus];
  for (auto id : w.panes) {
    Tab* t = ById(id);
    if (t->discarded && !t->view) EnsureLoaded(t);
    if (t->frozen) SetFrozen(id, false, "visible");
  }
  if (auto* win = Core::Get()->window()) win->Relayout();
}

void TabManager::SetWm(const json& a) {
  Workspace& w = ws();
  if (a.contains("gap") && a["gap"].is_number()) gap_ = std::clamp(a["gap"].get<int>(), 0, 24);
  if (a.contains("headers") && a["headers"].is_boolean()) headers_ = a["headers"].get<bool>();
  if (a.contains("ratio") && a["ratio"].is_number()) w.ratio = std::clamp(a["ratio"].get<double>(), 0.2, 0.8);
  if (a.contains("mode") && a["mode"].is_string()) {
    std::string mode = rb::ui::ModeName(rb::ui::ModeFromName(a["mode"].get<std::string>()));
    if (mode != w.mode) {
      w.mode = mode;
      if (mode == "single") {
        if (active_id_) w.panes = {active_id_};
        w.focus = 0;
      } else {
        // fill the new tiling with the most recently used tabs of the workspace
        std::vector<Tab*> rest;
        for (auto& t : tabs_)
          if (t->ws == w.id && !t->closing && !Has(w.panes, t->id)) rest.push_back(t.get());
        std::sort(rest.begin(), rest.end(), [](Tab* x, Tab* y) { return x->last_active_ms > y->last_active_ms; });
        const size_t want = mode == "split" ? 2 : 4;
        for (Tab* t : rest)
          if (w.panes.size() < want) w.panes.push_back(t->id);
      }
    }
  }
  Sync();
  Changed();
}

void TabManager::Place(int64_t tab, int slot) {
  Tab* t = ById(tab);
  if (!t || t->closing) return;
  Workspace& w = ws();
  if (t->ws != w.id) MoveTab(tab, w.id);
  const int n = static_cast<int>(w.panes.size());
  slot = std::clamp(slot, 0, n);
  auto at = std::find(w.panes.begin(), w.panes.end(), tab);
  if (at != w.panes.end()) {
    if (slot < n) std::swap(*at, w.panes[slot]);
    else slot = static_cast<int>(at - w.panes.begin());
  } else if (slot == n && n < rb::ui::MaxPanes(rb::ui::ModeFromName(w.mode))) {
    w.panes.push_back(tab);
  } else {
    slot = (std::min)(slot, (std::max)(0, n - 1));
    if (w.panes.empty()) w.panes.push_back(tab);
    else w.panes[slot] = tab;
  }
  w.focus = slot;
  t->last_active_ms = rb::NowMs();
  Sync();
  Changed();
}

void TabManager::Swap(int a, int b) {
  Workspace& w = ws();
  const int n = static_cast<int>(w.panes.size());
  if (a < 0 || b < 0 || a >= n || b >= n || a == b) return;
  std::swap(w.panes[a], w.panes[b]);
  if (w.focus == a) w.focus = b;
  else if (w.focus == b) w.focus = a;
  Sync();
  Changed();
}

void TabManager::Focus(int slot) {
  Workspace& w = ws();
  if (slot < 0 || slot >= static_cast<int>(w.panes.size())) return;
  Activate(w.panes[slot]);
}

void TabManager::RemovePane(int slot) {
  Workspace& w = ws();
  if (w.panes.size() <= 1 || slot < 0 || slot >= static_cast<int>(w.panes.size())) return;  // the tab stays open, only hidden
  const int64_t focused = w.panes[w.focus];
  w.panes.erase(w.panes.begin() + slot);
  auto it = std::find(w.panes.begin(), w.panes.end(), focused);
  w.focus = it != w.panes.end() ? static_cast<int>(it - w.panes.begin()) : (std::min)(slot, static_cast<int>(w.panes.size()) - 1);
  Sync();
  Changed();
}

int TabManager::AddWorkspace(const std::string& name) {
  if (workspaces_.size() >= kMaxWorkspaces) return 0;
  Workspace w;
  w.id = next_ws_++;
  w.name = rb::Trim(name).empty() ? "Пространство " + std::to_string(workspaces_.size() + 1) : rb::Trim(name).substr(0, 96);
  workspaces_.push_back(w);
  Changed();
  if (auto* win = Core::Get()->window()) win->Relayout();
  return w.id;
}

void TabManager::RenameWorkspace(int id, const std::string& name) {
  Workspace* w = FindWs(id);
  if (!w || rb::Trim(name).empty()) return;
  w->name = rb::Trim(name).substr(0, 96);
  Changed();
  if (auto* win = Core::Get()->window()) win->Relayout();
}

void TabManager::RemoveWorkspace(int id) {
  if (workspaces_.size() <= 1 || !FindWs(id)) return;
  int target = 0;
  for (auto& w : workspaces_)
    if (w.id != id && !target) target = w.id;
  for (auto& t : tabs_)
    if (t->ws == id) t->ws = target;  // tabs are never closed by removing a workspace
  workspaces_.erase(std::remove_if(workspaces_.begin(), workspaces_.end(), [&](auto& w) { return w.id == id; }), workspaces_.end());
  if (current_ws_ == id) current_ws_ = target;
  Sync();
  Changed();
}

void TabManager::SwitchWorkspace(int id) {
  if (!FindWs(id) || id == current_ws_) return;
  if (Tab* prev = Active()) prev->last_active_ms = rb::NowMs();
  current_ws_ = id;
  bool any = false;
  for (auto& t : tabs_) any = any || (t->ws == id && !t->closing);
  if (!any) {
    Create("rb://app/home.html");  // an empty workspace starts with a new tab
    return;
  }
  Sync();
  Changed();
}

void TabManager::MoveTab(int64_t tab, int ws_id) {
  Tab* t = ById(tab);
  Workspace* to = FindWs(ws_id);
  if (!t || !to || t->ws == ws_id) return;
  if (Workspace* from = FindWs(t->ws)) from->panes.erase(std::remove(from->panes.begin(), from->panes.end(), tab), from->panes.end());
  const int from_id = t->ws;
  t->ws = ws_id;
  bool left = false;
  for (auto& x : tabs_) left = left || (x->ws == from_id && !x->closing);
  if (!left && from_id == current_ws_) {
    Create("rb://app/home.html");
    return;
  }
  Sync();
  Changed();
}

void TabManager::Step(int delta) {
  std::vector<int64_t> ids;
  for (auto& t : tabs_)
    if (t->ws == current_ws_ && !t->closing) ids.push_back(t->id);
  auto it = std::find(ids.begin(), ids.end(), active_id_);
  if (ids.empty() || it == ids.end()) return;
  const size_t n = ids.size();
  Activate(ids[(static_cast<size_t>(it - ids.begin()) + n + (delta < 0 ? n - 1 : 1)) % n]);
}

json TabManager::WmSnapshot() const {
  std::map<int64_t, int> index;  // tab id -> index in the session snapshot
  int i = 0;
  for (auto& t : tabs_)
    if (Persisted(*t)) index[t->id] = i++;
  json list = json::array();
  int current = 0;
  for (size_t k = 0; k < workspaces_.size(); ++k) {
    auto& w = workspaces_[k];
    if (w.id == current_ws_) current = static_cast<int>(k);
    json tabs = json::array(), panes = json::array();
    for (auto& t : tabs_)
      if (t->ws == w.id && index.count(t->id)) tabs.push_back(index[t->id]);
    for (auto id : w.panes)
      if (index.count(id)) panes.push_back(index[id]);
    list.push_back({{"name", w.name}, {"mode", w.mode}, {"ratio", w.ratio}, {"tabs", tabs}, {"panes", panes}, {"focus", w.focus}});
  }
  return {{"version", 1}, {"gap", gap_}, {"headers", headers_}, {"current", current}, {"ws", list}};
}

void TabManager::RestoreWm(const json& s, const std::vector<int64_t>& ids) {
  if (!s.is_object() || !s.contains("ws") || !s["ws"].is_array() || s["ws"].empty()) return;
  auto id_at = [&](const json& v) -> int64_t {
    if (!v.is_number_integer()) return 0;
    const int64_t i = v.get<int64_t>();
    return i >= 0 && i < static_cast<int64_t>(ids.size()) ? ids[static_cast<size_t>(i)] : 0;
  };
  std::vector<Workspace> list;
  for (auto& j : s["ws"]) {
    if (!j.is_object() || list.size() >= kMaxWorkspaces) continue;
    Workspace w;
    w.id = static_cast<int>(list.size()) + 1;
    w.name = rb::Trim(j.value("name", "")).substr(0, 96);
    if (w.name.empty()) w.name = "Пространство " + std::to_string(w.id);
    w.mode = rb::ui::ModeName(rb::ui::ModeFromName(j.value("mode", "single")));
    w.ratio = std::clamp(j.value("ratio", 0.5), 0.2, 0.8);
    if (j.contains("tabs") && j["tabs"].is_array())
      for (auto& v : j["tabs"])
        if (Tab* t = ById(id_at(v))) t->ws = w.id;
    if (j.contains("panes") && j["panes"].is_array())
      for (auto& v : j["panes"])
        if (Tab* t = ById(id_at(v)); t && t->ws == w.id) w.panes.push_back(t->id);
    w.focus = j.value("focus", 0);
    list.push_back(std::move(w));
  }
  if (list.empty()) return;
  workspaces_ = std::move(list);
  next_ws_ = static_cast<int>(workspaces_.size()) + 1;
  for (auto& t : tabs_)
    if (!FindWs(t->ws)) t->ws = workspaces_.front().id;
  gap_ = std::clamp(s.value("gap", 6), 0, 24);
  headers_ = s.value("headers", true);
  const int current = s.value("current", 0);
  current_ws_ = workspaces_[static_cast<size_t>(std::clamp(current, 0, static_cast<int>(workspaces_.size()) - 1))].id;
}

void RegisterWmIpc(Ipc* ipc) {
  TabManager& tabs = Core::Get()->tabs();
  auto wm = [] { return Core::Get()->window()->WmJson(); };
  ipc->On("wm.state", [wm](const Call& c) { c.Ok(wm()); });
  ipc->On("wm.set", [&tabs, wm](const Call& c) { tabs.SetWm(c.args); c.Ok(wm()); });
  ipc->On("wm.place", [&tabs, wm](const Call& c) { tabs.Place(c.args.value("tab", int64_t{0}), c.args.value("slot", 0)); c.Ok(wm()); });
  ipc->On("wm.swap", [&tabs, wm](const Call& c) { tabs.Swap(c.args.value("a", -1), c.args.value("b", -1)); c.Ok(wm()); });
  ipc->On("wm.focus", [&tabs, wm](const Call& c) { tabs.Focus(c.args.value("slot", -1)); c.Ok(wm()); });
  ipc->On("wm.remove", [&tabs, wm](const Call& c) { tabs.RemovePane(c.args.value("slot", -1)); c.Ok(wm()); });
  ipc->On("ws.add", [&tabs, wm](const Call& c) {
    int id = tabs.AddWorkspace(c.args.value("name", ""));
    if (!id) return c.Fail("не больше 8 рабочих пространств");
    json r = wm();
    r["id"] = id;
    c.Ok(r);
  });
  ipc->On("ws.remove", [&tabs, wm](const Call& c) {
    if (tabs.workspaces().size() <= 1) return c.Fail("последнее рабочее пространство удалить нельзя");
    tabs.RemoveWorkspace(c.args.value("id", 0));
    c.Ok(wm());
  });
  ipc->On("ws.rename", [&tabs, wm](const Call& c) { tabs.RenameWorkspace(c.args.value("id", 0), c.args.value("name", "")); c.Ok(wm()); });
  ipc->On("ws.switch", [&tabs, wm](const Call& c) { tabs.SwitchWorkspace(c.args.value("id", 0)); c.Ok(wm()); });
  ipc->On("ws.moveTab", [&tabs, wm](const Call& c) { tabs.MoveTab(c.args.value("tab", int64_t{0}), c.args.value("ws", 0)); c.Ok(wm()); });
}

}  // namespace rbapp
