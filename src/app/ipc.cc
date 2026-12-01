#include "ipc.h"

#include <windows.h>

#include "client.h"
#include "common/util.h"
#include "include/cef_menu_model.h"
#include "include/cef_menu_model_delegate.h"
#include "include/cef_version.h"
#include "store/db.h"
#include "store/settings.h"
#include "window.h"

namespace rbapp {

void Call::Ok(const json& value) const {
  if (!CefCurrentlyOn(TID_UI)) {
    Call copy = *this;
    PostUI([copy, value] { copy.Ok(value); });
    return;
  }
  cb->Success(value.dump(-1, ' ', false, json::error_handler_t::replace));
}

void Call::Fail(const std::string& message) const {
  if (!CefCurrentlyOn(TID_UI)) {
    Call copy = *this;
    PostUI([copy, message] { copy.Fail(message); });
    return;
  }
  cb->Failure(1, message);
}

namespace {

// Native popup menu (main menu, tab menu). Kept alive until it closes.
class MenuDelegate : public CefMenuModelDelegate {
 public:
  std::map<int, std::function<void()>> actions;
  void ExecuteCommand(CefRefPtr<CefMenuModel>, int id, cef_event_flags_t) override {
    auto it = actions.find(id);
    if (it != actions.end()) {
      auto fn = it->second;
      PostUI(fn);  // run after the menu is fully dismissed
    }
  }
  IMPLEMENT_REFCOUNTING(MenuDelegate);
};
CefRefPtr<MenuDelegate> g_menu_delegate;
CefRefPtr<CefMenuModel> g_menu;

struct MenuItem {
  std::string label;  // empty = separator
  std::function<void()> fn;
  bool checked = false, checkable = false, enabled = true;
};

void ShowMenu(const Call& c, const std::vector<MenuItem>& items) {
  CefRefPtr<CefBrowserView> view = CefBrowserView::GetForBrowser(c.browser);
  auto* w = Core::Get()->window();
  if (!view || !w->window()) return;
  g_menu_delegate = new MenuDelegate;
  g_menu = CefMenuModel::CreateMenuModel(g_menu_delegate);
  int id = 1;
  for (auto& it : items) {
    if (it.label.empty()) {
      g_menu->AddSeparator();
      continue;
    }
    if (it.checkable) {
      g_menu->AddCheckItem(id, it.label);
      g_menu->SetChecked(id, it.checked);
    } else {
      g_menu->AddItem(id, it.label);
    }
    g_menu->SetEnabled(id, it.enabled);
    g_menu_delegate->actions[id] = it.fn;
    ++id;
  }
  CefPoint pt(c.args.value("x", 0), c.args.value("y", 0));
  view->ConvertPointToScreen(pt);
  w->window()->ShowMenu(g_menu, pt, CEF_MENU_ANCHOR_TOPLEFT);
}

json HistoryJson(const std::vector<rb::store::HistoryRow>& rows) {
  json a = json::array();
  for (auto& r : rows) a.push_back({{"url", r.url}, {"title", r.title}, {"visits", r.visit_count}, {"last", r.last_visit}});
  return a;
}

json BookmarkJson(const rb::store::BookmarkRow& b) {
  return {{"id", b.id}, {"parent", b.parent_id}, {"title", b.title}, {"url", b.url}, {"position", b.position}, {"folder", b.is_folder}};
}

// Depth-first search for bookmark ids with this URL (store thread).
void FindBookmarks(rb::store::ProfileDb& db, int64_t parent, const std::string& url, std::vector<int64_t>& out) {
  for (auto& b : db.ListChildren(parent)) {
    if (b.is_folder) FindBookmarks(db, b.id, url, out);
    else if (b.url == url) out.push_back(b.id);
  }
}

class FileDialogCb : public CefRunFileDialogCallback {
 public:
  explicit FileDialogCb(std::function<void(const std::vector<CefString>&)> fn) : fn_(std::move(fn)) {}
  void OnFileDialogDismissed(const std::vector<CefString>& paths) override { fn_(paths); }

 private:
  std::function<void(const std::vector<CefString>&)> fn_;
  IMPLEMENT_REFCOUNTING(FileDialogCb);
};

}  // namespace

void RunFileDialog(CefRefPtr<CefBrowser> browser, cef_file_dialog_mode_t mode, const std::string& title, const std::string& default_name,
                   std::function<void(const std::vector<CefString>&)> fn) {
  browser->GetHost()->RunFileDialog(mode, title, default_name, {}, new FileDialogCb(std::move(fn)));
}

Ipc::Ipc() { RegisterCore(); }

bool Ipc::OnQuery(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, int64_t, const CefString& request, bool,
                  CefRefPtr<Callback> callback) {
  // Trust boundary: only the browser's own pages, only their main frame.
  if (!frame->IsMain() || !rb::StartsWith(frame->GetURL().ToString(), "rb://app/")) {
    callback->Failure(403, "forbidden");
    return true;
  }
  json req = json::parse(request.ToString(), nullptr, false);
  if (!req.is_object() || !req.contains("cmd") || !req["cmd"].is_string()) {
    callback->Failure(400, "bad request");
    return true;
  }
  auto it = handlers_.find(req["cmd"].get<std::string>());
  if (it == handlers_.end()) {
    callback->Failure(404, "unknown command " + req["cmd"].get<std::string>());
    return true;
  }
  Call c;
  c.args = req.contains("args") && req["args"].is_object() ? req["args"] : json::object();
  c.browser = browser;
  if (Tab* t = Core::Get()->tabs().ByBrowser(browser)) c.tab_id = t->id;
  c.cb = callback;
  try {
    it->second(c);
  } catch (const std::exception& e) {
    callback->Failure(500, std::string("bad arguments: ") + e.what());
  }
  return true;
}

void Ipc::RegisterCore() {
  Core* core = Core::Get();
  auto& tabs = core->tabs();
  auto id_of = [](const Call& c) { return c.args.value("id", int64_t{0}); };

  On("app.info", [](const Call& c) {
    auto& p = GetPaths();
    c.Ok({{"version", RB_VERSION}, {"cef", CEF_VERSION}, {"chromium", std::to_string(CHROME_VERSION_MAJOR) + "." + std::to_string(CHROME_VERSION_MINOR) + "." +
                                                             std::to_string(CHROME_VERSION_BUILD) + "." + std::to_string(CHROME_VERSION_PATCH)},
          {"profile", p.profile_name}, {"portable", p.portable}, {"dataDir", rb::WideToUtf8(p.data_root.wstring())},
          {"profileDir", rb::WideToUtf8(p.profile_dir.wstring())}});
  });

  // ---- tabs
  On("tabs.list", [&tabs](const Call& c) { c.Ok(tabs.ToJson()); });
  On("tabs.new", [&tabs, core](const Call& c) {
    NewTabOptions o;
    o.background = c.args.value("background", false);
    o.priv = c.args.value("private", false);
    std::string url = c.args.value("url", "");
    Tab* t = tabs.Create(url.empty() ? (o.priv ? "about:blank" : "rb://app/home.html") : core->ResolveInput(url), o);
    if (url.empty()) core->window()->FocusAddressBar();
    c.Ok({{"id", t->id}});
  });
  On("tabs.close", [&tabs, id_of](const Call& c) { tabs.Close(id_of(c)); c.Ok(); });
  On("tabs.activate", [&tabs, id_of](const Call& c) { tabs.Activate(id_of(c)); c.Ok(); });
  On("tabs.move", [&tabs, id_of](const Call& c) { tabs.Move(id_of(c), c.args.value("index", 0)); c.Ok(); });
  On("tabs.navigate", [&tabs, id_of](const Call& c) {
    int64_t id = id_of(c) ? id_of(c) : tabs.active_id();
    tabs.Navigate(id, c.args.value("url", ""));
    if (Tab* t = tabs.ById(id); t && t->view) t->view->RequestFocus();
    c.Ok();
  });
  On("tabs.set", [&tabs, id_of](const Call& c) {
    Tab* t = tabs.ById(id_of(c));
    if (!t) return c.Fail("no such tab");
    if (c.args.contains("pinned")) t->pinned = c.args["pinned"].get<bool>();
    if (c.args.contains("protect")) t->protect = c.args["protect"].get<bool>();
    if (c.args.contains("muted")) {
      t->muted = c.args["muted"].get<bool>();
      if (t->browser) t->browser->GetHost()->SetAudioMuted(t->muted);
    }
    tabs.Changed();
    c.Ok();
  });
  On("tabs.duplicate", [&tabs, id_of](const Call& c) {
    if (Tab* t = tabs.ById(id_of(c))) {
      NewTabOptions o;
      o.opener = t->id;
      o.priv = t->priv;
      tabs.Create(t->url, o);
    }
    c.Ok();
  });
  On("tabs.closeOthers", [&tabs, id_of](const Call& c) {
    std::vector<int64_t> ids;
    for (auto& t : tabs.tabs())
      if (t->id != id_of(c) && !t->pinned) ids.push_back(t->id);
    for (auto id : ids) tabs.Close(id);
    c.Ok();
  });
  On("tabs.menu", [&tabs, id_of](const Call& c) {
    Tab* t = tabs.ById(id_of(c));
    if (!t) return c.Fail("no such tab");
    int64_t id = t->id;
    auto set = [&tabs, id](std::function<void(Tab*)> fn) {
      return [&tabs, id, fn] {
        if (Tab* x = tabs.ById(id)) {
          fn(x);
          tabs.Changed();
        }
      };
    };
    bool can_unload = t->browser && !tabs.IsVisible(id);
    ShowMenu(c, {
      {"Новая вкладка справа", [&tabs, id] { NewTabOptions o; o.opener = id; tabs.Create("rb://app/home.html", o); }},
      {"Дублировать", [&tabs, id] { if (Tab* x = tabs.ById(id)) { NewTabOptions o; o.opener = id; o.priv = x->priv; tabs.Create(x->url, o); } }},
      {"Перезагрузить", [&tabs, id] { if (Tab* x = tabs.ById(id)) { if (x->browser) x->browser->Reload(); else tabs.EnsureLoaded(x); } }},
      {},
      {"Закрепить", set([](Tab* x) { x->pinned = !x->pinned; }), t->pinned, true},
      {"Без звука", set([](Tab* x) { x->muted = !x->muted; if (x->browser) x->browser->GetHost()->SetAudioMuted(x->muted); }), t->muted, true},
      {"Никогда не выгружать", set([](Tab* x) { x->protect = !x->protect; }), t->protect, true},
      {"Выгрузить из памяти", [&tabs, id] { tabs.Discard(id, "выгружена вручную"); }, false, false, can_unload},
      {},
      {"Закрыть", [&tabs, id] { tabs.Close(id); }},
      {"Закрыть остальные", [&tabs, id] {
         std::vector<int64_t> ids;
         for (auto& x : tabs.tabs()) if (x->id != id && !x->pinned) ids.push_back(x->id);
         for (auto i : ids) tabs.Close(i);
       }},
      {"Открыть закрытую вкладку", [&tabs] { tabs.ReopenClosed(); }},
    });
    c.Ok();
  });
  On("tabs.find", [&tabs](const Call& c) {
    Tab* t = tabs.Active();
    if (!t || !t->browser) return c.Ok();
    std::string text = c.args.value("text", "");
    if (text.empty() || c.args.value("stop", false)) t->browser->GetHost()->StopFinding(true);
    else t->browser->GetHost()->Find(text, c.args.value("forward", true), false, c.args.value("next", false));
    c.Ok();
  });

  // ---- window / commands
  On("cmd.run", [](const Call& c) { c.Ok({{"handled", RunCommand(c.args.value("name", ""))}}); });
  On("win.control", [core](const Call& c) {
    auto w = core->window()->window();
    std::string a = c.args.value("action", "");
    if (!w) return c.Ok();
    if (a == "minimize") w->Minimize();
    else if (a == "maximize") { if (w->IsMaximized()) w->Restore(); else w->Maximize(); }
    else if (a == "close") w->Close();
    c.Ok({{"maximized", w->IsMaximized()}});
  });
  On("win.menu", [core](const Call& c) {
    auto run = [](const char* name) { return [name] { RunCommand(name); }; };
    ShowMenu(c, {
      {"Новая вкладка\tCtrl+T", run("new-tab")},
      {"Новая приватная вкладка\tCtrl+Shift+N", run("new-private-tab")},
      {},
      {"История\tCtrl+H", run("history")},
      {"Закладки\tCtrl+Shift+B", run("bookmarks")},
      {"Загрузки\tCtrl+J", run("downloads")},
      {"Медиагалерея кэша", run("mediagallery")},
      {},
      {"Сетевой центр (панель)", run("network-center")},
      {"ProxyHead — сеть", run("proxyhead")},
      {"Центр ресурсов\tShift+Esc", run("resources")},
      {},
      {"Настроить интерфейс…	Ctrl+Alt+C", run("customize-ui")},
      {"Найти на странице\tCtrl+F", run("find")},
      {"Печать\tCtrl+P", run("print")},
      {"Инструменты разработчика\tF12", run("devtools")},
      {},
      {"Настройки", run("settings")},
      {"О браузере", run("about")},
      {"Выход", run("close-window")},
    });
    c.Ok();
  });
  On("perm.answer", [](const Call& c) { AnswerPermission(c.args.value("id", 0), c.args.value("allow", false)); c.Ok(); });
  On("clipboard.copy", [](const Call& c) { CopyTextToClipboard(c.args.value("text", "")); c.Ok(); });

  // ---- settings
  On("settings.dump", [core](const Call& c) { c.Ok(core->settings().Dump()); });
  On("settings.set", [core](const Call& c) {
    std::string err;
    if (!core->settings().Set(c.args.value("path", ""), c.args.contains("value") ? c.args["value"] : json(), &err)) return c.Fail(err);
    c.Ok();
  });

  // ---- history / suggestions
  On("nav.suggest", [core](const Call& c) {
    std::string text = c.args.value("text", "");
    core->PostStore([core, c, text] {
      json a = json::array();
      for (auto& s : core->db().Suggest(text, 8)) a.push_back({{"url", s.url}, {"title", s.title}, {"bookmarked", s.bookmarked}});
      c.Ok({{"items", a}});
    });
  });
  On("history.query", [core](const Call& c) {
    std::string text = c.args.value("text", "");
    int limit = c.args.value("limit", 200), offset = c.args.value("offset", 0);
    core->PostStore([=] { c.Ok({{"items", HistoryJson(core->db().QueryHistory(text, limit, offset))}}); });
  });
  On("history.delete", [core](const Call& c) {
    std::string url = c.args.value("url", "");
    core->PostStore([=] { core->db().DeleteHistoryUrl(url); c.Ok(); });
  });
  On("history.clear", [core](const Call& c) {
    int64_t since = c.args.value("since", int64_t{0});
    core->PostStore([=] { core->db().ClearHistory(since); c.Ok(); });
  });

  // ---- bookmarks
  On("bookmarks.list", [core](const Call& c) {
    int64_t parent = c.args.value("parent", int64_t{0});
    core->PostStore([=] {
      json a = json::array();
      for (auto& b : core->db().ListChildren(parent)) a.push_back(BookmarkJson(b));
      c.Ok({{"items", a}});
    });
  });
  On("bookmarks.add", [core](const Call& c) {
    int64_t parent = c.args.value("parent", int64_t{0});
    std::string title = c.args.value("title", ""), url = c.args.value("url", "");
    bool folder = c.args.value("folder", false);
    core->PostStore([=] {
      std::string err;
      auto id = folder ? core->db().AddFolder(parent, title, &err) : core->db().AddBookmark(parent, title, url, &err);
      if (!id) return c.Fail(err);
      c.Ok({{"id", *id}});
      core->Emit("bookmarks", json::object());
    });
  });
  On("bookmarks.update", [core](const Call& c) {
    int64_t id = c.args.value("id", int64_t{0});
    std::string title = c.args.value("title", ""), url = c.args.value("url", "");
    core->PostStore([=] { std::string err; if (!core->db().UpdateBookmark(id, title, url, &err)) return c.Fail(err); c.Ok(); });
  });
  On("bookmarks.move", [core](const Call& c) {
    int64_t id = c.args.value("id", int64_t{0}), parent = c.args.value("parent", int64_t{0});
    int pos = c.args.value("position", 0);
    core->PostStore([=] { std::string err; if (!core->db().MoveBookmark(id, parent, pos, &err)) return c.Fail(err); c.Ok(); });
  });
  On("bookmarks.remove", [core](const Call& c) {
    int64_t id = c.args.value("id", int64_t{0});
    core->PostStore([=] { core->db().RemoveBookmark(id); c.Ok(); core->Emit("bookmarks", json::object()); });
  });
  On("bookmarks.state", [core](const Call& c) {
    std::string url = c.args.value("url", "");
    core->PostStore([=] { c.Ok({{"bookmarked", core->db().IsBookmarked(url)}}); });
  });
  On("bookmarks.toggle", [core](const Call& c) {
    std::string url = c.args.value("url", ""), title = c.args.value("title", "");
    core->PostStore([=] {
      std::vector<int64_t> ids;
      FindBookmarks(core->db(), 0, url, ids);
      if (ids.empty()) core->db().AddBookmark(0, title.empty() ? url : title, url);
      else for (auto id : ids) core->db().RemoveBookmark(id);
      c.Ok({{"bookmarked", ids.empty()}});
      core->Emit("bookmarks", json::object());
    });
  });
  On("bookmarks.export", [core](const Call& c) {
    RunFileDialog(c.browser, FILE_DIALOG_SAVE, "Экспорт закладок", "bookmarks.html", [=](const std::vector<CefString>& paths) {
      if (paths.empty()) return c.Ok({{"cancelled", true}});
      std::wstring path = paths[0].ToWString();
      core->PostStore([=] {
        bool ok = rb::WriteFileAtomic(path, core->db().ExportBookmarksHtml());
        if (!ok) return c.Fail("не удалось записать файл");
        c.Ok({{"path", rb::WideToUtf8(path)}});
      });
    });
  });
  On("bookmarks.import", [core](const Call& c) {
    RunFileDialog(c.browser, FILE_DIALOG_OPEN, "Импорт закладок (HTML)", "", [=](const std::vector<CefString>& paths) {
      if (paths.empty()) return c.Ok({{"cancelled", true}});
      std::wstring path = paths[0].ToWString();
      core->PostStore([=] {
        auto html = rb::ReadFile(path);
        std::string err;
        if (!html || !core->db().ImportBookmarksHtml(*html, &err)) return c.Fail(err.empty() ? "не удалось прочитать файл" : err);
        c.Ok();
        core->Emit("bookmarks", json::object());
      });
    });
  });

  // ---- profiles: each profile is its own process tree with its own data directory
  On("profiles.list", [](const Call& c) {
    json a = json::array();
    std::error_code ec;
    for (auto& e : std::filesystem::directory_iterator(GetPaths().data_root / "profiles", ec))
      if (e.is_directory()) a.push_back(rb::WideToUtf8(e.path().filename().wstring()));
    c.Ok({{"items", a}, {"current", GetPaths().profile_name}});
  });
  On("profiles.open", [](const Call& c) {
    std::string name = rb::SanitizeFileName(c.args.value("name", ""));
    if (name.empty() || name == "file") return c.Fail("пустое имя профиля");
    auto& p = GetPaths();
    std::wstring cmd = L"\"" + (p.exe_dir / "CefBrowser.exe").wstring() + L"\" --profile=\"" + rb::Utf8ToWide(name) + L"\"";
    if (p.portable) cmd += L" --rb-data-dir=\"" + p.data_root.wstring() + L"\"";
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return c.Fail("не удалось запустить профиль");
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    c.Ok();
  });
}

}  // namespace rbapp
