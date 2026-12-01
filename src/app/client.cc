#include "client.h"

#include <windows.h>

#include <map>

#include "app.h"
#include "cache_engine.h"
#include "common/util.h"
#include "core.h"
#include "downloads.h"
#include "include/cef_parser.h"
#include "mem_manager.h"
#include "store/db.h"
#include "store/settings.h"
#include "ui_config.h"
#include "window.h"

namespace rbapp {

namespace {

enum MenuId {
  kOpenLinkTab = MENU_ID_USER_FIRST,
  kOpenLinkPrivate,
  kCopyLink,
  kSaveLink,
  kOpenImage,
  kSaveImage,
  kCopyImageUrl,
  kSaveMedia,
  kSearchSelection,
  kInspect,
};

struct PendingPermission {
  CefRefPtr<CefMediaAccessCallback> media;
  uint32_t media_requested = 0;
  CefRefPtr<CefPermissionPromptCallback> prompt;
  int64_t tab_id = 0;
};
std::map<int, PendingPermission> g_permissions;
int g_next_permission = 1;

std::string ErrorPage(const std::string& url, int code, const std::string& text) {
  auto esc = [](std::string s) {
    std::string o;
    for (char c : s) {
      if (c == '<') o += "&lt;";
      else if (c == '>') o += "&gt;";
      else if (c == '&') o += "&amp;";
      else if (c == '"') o += "&quot;";
      else o += c;
    }
    return o;
  };
  // What happened, in the user's words; the Chromium code stays as small print for bug reports.
  const char* why = "Соединение с сайтом установить не удалось.";
  if (code == -105 || code == -137)
    why = "Сайт с таким именем не найден. Проверьте, нет ли опечатки в адресе. Если адрес верный, имя не выдаёт ваш DNS: "
          "так бывает и когда сайт заблокирован.";
  else if (code == -106)
    why = "Нет подключения к интернету. Проверьте Wi-Fi или кабель.";
  else if (code == -130 || code == -115 || code == -120 || code == -336)
    why = "Прокси не отвечает. Браузер не переходит на прямое соединение сам: проверьте профиль прокси или смените режим.";
  else if (code <= -200 && code > -300)
    why = "Не удалось проверить сертификат сайта, поэтому соединение не установлено: оно было бы небезопасным.";
  else if (code == -7 || code == -100 || code == -101 || code == -102 || code == -104 || code == -109 || code == -118)
    why = "Сервер не ответил или соединение оборвалось. Так бывает, когда сайт не работает или соединение с ним блокируется по пути.";
  std::string html =
      "<!doctype html><meta charset=utf-8><title>Страница недоступна</title>"
      "<style>:root{color-scheme:dark light;--bg:#181a1f;--fg:#d7dae0;--mut:#a3a8b4;--acc:#8fb4ff;--line:#353e4b}"
      "@media(prefers-color-scheme:light){:root{--bg:#f7f9fc;--fg:#202b3b;--mut:#667789;--acc:#245ab7;--line:#dce3eb}}"
      "body{font:15px 'Segoe UI',sans-serif;background:var(--bg);color:var(--fg);display:grid;place-items:center;height:100vh;margin:0}"
      "main{max-width:560px;padding:32px}h1{font-size:22px;margin:0 0 12px}code{color:var(--acc);word-break:break-all}"
      "p{line-height:1.5;color:var(--mut)}.why{color:var(--fg)}small{color:var(--mut)}"
      "a.btn{display:inline-block;margin:4px 8px 4px 0;padding:8px 16px;border:1px solid var(--line);border-radius:8px;color:var(--fg);text-decoration:none}"
      "a.btn:first-child{background:var(--acc);border-color:var(--acc);color:var(--bg)}a.btn:focus-visible{outline:2px solid var(--acc);outline-offset:2px}"
      "</style><main><h1>Не удалось открыть страницу</h1><p><code>" +
      esc(url) + "</code></p><p class=why>" + why + "</p><p><a class=btn href=\"" + esc(url) +
      "\">Повторить</a><a class=btn href=\"rb://app/proxyhead.html\">Настройки сети</a></p>"
      "<p>На странице настроек сети выбираются прокси, обход блокировок и DNS. "
      "Сам браузер режим не переключает: это делаете только вы.</p><p><small>" +
      esc(text) + " (" + std::to_string(code) + ")</small></p></main>";
  return "data:text/html;charset=utf-8;base64," + rb::Base64Encode(html);
}

void OpenDevTools(CefRefPtr<CefBrowser> browser, const CefPoint& at = CefPoint()) {
  CefWindowInfo wi;
  wi.SetAsPopup(nullptr, "DevTools");
  wi.runtime_style = CEF_RUNTIME_STYLE_ALLOY;
  browser->GetHost()->ShowDevTools(wi, nullptr, CefBrowserSettings(), at);
}

bool Shortcut(const CefKeyEvent& e) { return Core::Get()->ui() && Core::Get()->ui()->Shortcut(e); }

class NavVisitor : public CefNavigationEntryVisitor {
 public:
  explicit NavVisitor(int64_t tab) : tab_(tab) {}
  bool Visit(CefRefPtr<CefNavigationEntry> entry, bool current, int index, int total) override {
    if (index == 0) nav_.clear();
    nav_.push_back({entry->GetURL().ToString(), entry->GetTitle().ToString()});
    if (current) {
      current_ = index;
      post_ = entry->HasPostData();
    }
    if (index == total - 1) {
      if (Tab* t = Core::Get()->tabs().ById(tab_)) {
        // keep only what a restore can use: the list is for display, the current URL is reloaded
        t->nav = nav_;
        t->nav_index = current_;
        t->post_page = post_;
        Core::Get()->SaveSessionSoon();
      }
    }
    return true;
  }

 private:
  int64_t tab_;
  std::vector<std::pair<std::string, std::string>> nav_;
  int current_ = -1;
  bool post_ = false;
  IMPLEMENT_REFCOUNTING(NavVisitor);
};

class TabClient : public CefClient,
                  public CefDisplayHandler,
                  public CefLoadHandler,
                  public CefLifeSpanHandler,
                  public CefRequestHandler,
                  public CefContextMenuHandler,
                  public CefKeyboardHandler,
                  public CefPermissionHandler,
                  public CefFindHandler {
 public:
  CefRefPtr<CefDisplayHandler> GetDisplayHandler() override { return this; }
  CefRefPtr<CefLoadHandler> GetLoadHandler() override { return this; }
  CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override { return this; }
  CefRefPtr<CefRequestHandler> GetRequestHandler() override { return this; }
  CefRefPtr<CefContextMenuHandler> GetContextMenuHandler() override { return this; }
  CefRefPtr<CefKeyboardHandler> GetKeyboardHandler() override { return this; }
  CefRefPtr<CefPermissionHandler> GetPermissionHandler() override { return this; }
  CefRefPtr<CefFindHandler> GetFindHandler() override { return this; }
  CefRefPtr<CefDownloadHandler> GetDownloadHandler() override { return Core::Get()->downloads()->handler(); }

  bool OnProcessMessageReceived(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefProcessId source,
                                CefRefPtr<CefProcessMessage> message) override {
    if (Core::Get()->router()->OnProcessMessageReceived(browser, frame, source, message)) return true;
    if (message->GetName() == kMsgFacts) {
      auto a = message->GetArgumentList();
      Core::Get()->mem()->OnFacts(browser, frame->IsMain(), a->GetInt(0), static_cast<uint32_t>(a->GetInt(1)), a->GetInt(2), a->GetInt(3));
      return true;
    }
    return false;
  }

  // ---- display
  void OnAddressChange(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, const CefString& url) override {
    Tab* t = Core::Get()->tabs().ByBrowser(browser);
    if (!t || !frame->IsMain()) return;
    std::string u = url.ToString();
    if (rb::StartsWith(u, "data:text/html") && !t->failed_url.empty()) return;  // our error page
    t->url = u;
    Core::Get()->tabs().Changed();
  }
  void OnTitleChange(CefRefPtr<CefBrowser> browser, const CefString& title) override {
    Tab* t = Core::Get()->tabs().ByBrowser(browser);
    if (!t) return;
    t->title = title.ToString();
    if (!t->priv && rb::StartsWith(t->url, "http") && t->failed_url.empty()) {
      std::string url = t->url, ttl = t->title;
      Core::Get()->PostStore([url, ttl] { Core::Get()->db().UpdateTitle(url, ttl); });
    }
    Core::Get()->tabs().Changed();
  }
  void OnFaviconURLChange(CefRefPtr<CefBrowser> browser, const std::vector<CefString>& urls) override {
    Tab* t = Core::Get()->tabs().ByBrowser(browser);
    if (!t) return;
    t->favicon = urls.empty() ? "" : urls[0].ToString();
    Core::Get()->tabs().Changed();
  }
  void OnLoadingProgressChange(CefRefPtr<CefBrowser> browser, double progress) override {
    if (Tab* t = Core::Get()->tabs().ByBrowser(browser)) {
      t->progress = progress;
      Core::Get()->tabs().Changed();
    }
  }
  void OnFullscreenModeChange(CefRefPtr<CefBrowser> browser, bool fullscreen) override {
    Tab* t = Core::Get()->tabs().ByBrowser(browser);
    if (t && t->id == Core::Get()->tabs().active_id()) Core::Get()->window()->SetContentFullscreen(fullscreen);
  }
  void OnMediaAccessChange(CefRefPtr<CefBrowser> browser, bool video, bool audio) override {
    if (Tab* t = Core::Get()->tabs().ByBrowser(browser)) {
      t->capturing = video || audio;
      Core::Get()->tabs().Changed();
    }
  }
  void OnStatusMessage(CefRefPtr<CefBrowser> browser, const CefString& value) override {
    Tab* t = Core::Get()->tabs().ByBrowser(browser);
    if (t && t->id == Core::Get()->tabs().active_id()) Core::Get()->Emit("status", {{"text", value.ToString()}});
  }

  // ---- load
  void OnLoadingStateChange(CefRefPtr<CefBrowser> browser, bool loading, bool back, bool fwd) override {
    Tab* t = Core::Get()->tabs().ByBrowser(browser);
    if (!t) return;
    t->loading = loading;
    t->can_back = back;
    t->can_fwd = fwd;
    if (!loading) {
      t->progress = 1;
      browser->GetHost()->GetNavigationEntries(new NavVisitor(t->id), false);
    }
    Core::Get()->tabs().Changed();
  }
  void OnLoadStart(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, TransitionType) override {
    Tab* t = Core::Get()->tabs().ByBrowser(browser);
    if (!t || !frame->IsMain()) return;
    if (!rb::StartsWith(frame->GetURL().ToString(), "data:text/html")) t->failed_url.clear();
  }
  void OnLoadEnd(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, int status) override {
    Tab* t = Core::Get()->tabs().ByBrowser(browser);
    if (!t || !frame->IsMain()) return;
    std::string url = frame->GetURL().ToString();
    if (t->scroll_y > 0 && url == t->url) {
      // restored (previously discarded) tab: put the viewport back where it was
      frame->ExecuteJavaScript("scrollTo(0," + std::to_string(t->scroll_y) + ")", url, 0);
      t->scroll_y = 0;
    }
    if (!t->priv && rb::StartsWith(url, "http") && t->failed_url.empty() && status > 0 && status < 400) {
      std::string title = t->title;
      int64_t now = rb::NowSec();
      Core::Get()->PostStore([url, title, now] { Core::Get()->db().AddVisit(url, title, now); });
    }
  }
  void OnLoadError(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, ErrorCode code, const CefString& text,
                   const CefString& failed_url) override {
    Tab* t = Core::Get()->tabs().ByBrowser(browser);
    if (!t || !frame->IsMain() || code == ERR_ABORTED) return;
    std::string url = failed_url.ToString();
    if (rb::StartsWith(url, "data:") || rb::StartsWith(url, "rb:")) return;
    t->failed_url = url;
    rb::Log("nav", "load error " + std::to_string(code) + " " + rb::UrlHost(url));
    frame->LoadURL(ErrorPage(url, code, text.ToString()));
  }

  // ---- life span
  void OnAfterCreated(CefRefPtr<CefBrowser> browser) override {
    CefRefPtr<CefBrowserView> view = CefBrowserView::GetForBrowser(browser);
    if (!view) return;
    Tab* t = Core::Get()->tabs().ById(view->GetID());
    if (t && !t->browser) Core::Get()->tabs().OnBrowserCreated(t, browser);
  }
  bool OnBeforePopup(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame>, int, const CefString& target_url, const CefString&,
                     cef_window_open_disposition_t, bool user_gesture, const CefPopupFeatures&, CefWindowInfo&, CefRefPtr<CefClient>&,
                     CefBrowserSettings&, CefRefPtr<CefDictionaryValue>&, bool*) override {
    if (!user_gesture) {
      rb::Log("nav", "blocked popup without user gesture from " + rb::UrlHost(browser->GetMainFrame()->GetURL().ToString()));
      Core::Get()->Emit("toast", {{"text", "Заблокировано всплывающее окно: " + rb::UrlHost(target_url.ToString())}});
      return true;
    }
    return false;  // TabViewDelegate::OnPopupBrowserViewCreated turns it into a tab
  }
  // Reached after beforeunload handlers agreed. We finish the close ourselves by destroying the view.
  bool DoClose(CefRefPtr<CefBrowser> browser) override {
    if (Tab* t = Core::Get()->tabs().ByBrowser(browser)) {
      int64_t id = t->id;
      PostUI([id] { Core::Get()->tabs().DestroyView(id); });
    }
    return true;
  }
  void OnBeforeClose(CefRefPtr<CefBrowser> browser) override {
    Core::Get()->router()->OnBeforeClose(browser);
    Core::Get()->mem()->OnBrowserClosed(browser);
    for (auto it = g_permissions.begin(); it != g_permissions.end();) {
      Tab* t = Core::Get()->tabs().ByBrowser(browser);
      if (t && it->second.tab_id == t->id) it = g_permissions.erase(it);
      else ++it;
    }
    Core::Get()->tabs().OnBrowserClosed(browser);
  }

  // ---- request
  bool OnBeforeBrowse(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefRefPtr<CefRequest> request, bool, bool) override {
    Core::Get()->router()->OnBeforeBrowse(browser, frame);
    Tab* t = Core::Get()->tabs().ByBrowser(browser);
    std::string url = request->GetURL().ToString();
    if (IsInternalUrl(url)) {
      // Web content may not navigate into the browser's own pages; only the address bar / UI may.
      // One exception: the "network settings" button of our own error page (generated here, shown only after a
      // failed load; web content cannot navigate the top frame to a data: URL itself).
      bool from_internal = t && (IsInternalUrl(t->url) || (url == "rb://app/proxyhead.html" && !t->failed_url.empty() &&
                                                         rb::StartsWith(frame->GetURL().ToString(), "data:text/html")));
      if (!frame->IsMain() || !t || t->priv || !(t->allow_internal_nav || from_internal)) return true;
    }
    if (t && frame->IsMain()) t->allow_internal_nav = false;
    return false;
  }
  bool OnOpenURLFromTab(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame>, const CefString& url, cef_window_open_disposition_t disposition,
                        bool user_gesture) override {
    if (!user_gesture) return false;
    Tab* t = Core::Get()->tabs().ByBrowser(browser);
    std::string u = url.ToString();
    if (IsInternalUrl(u) && !(t && IsInternalUrl(t->url))) return true;
    NewTabOptions o;
    o.background = disposition == CEF_WOD_NEW_BACKGROUND_TAB;
    o.priv = t && t->priv;
    o.opener = t ? t->id : 0;
    Core::Get()->tabs().Create(u, o);
    return true;
  }
  CefRefPtr<CefResourceRequestHandler> GetResourceRequestHandler(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefRequest> request,
                                                                 bool, bool, const CefString&, bool&) override {
    std::string url = request->GetURL().ToString();
    if (!rb::StartsWith(url, "http")) return nullptr;
    return Core::Get()->cache()->request_handler();
  }
  void OnRenderProcessTerminated(CefRefPtr<CefBrowser> browser, TerminationStatus status, int code, const CefString&) override {
    Core::Get()->router()->OnRenderProcessTerminated(browser);
    Tab* t = Core::Get()->tabs().ByBrowser(browser);
    if (!t || t->discarding || t->closing) return;
    rb::Log("tabs", "renderer terminated status=" + std::to_string(status) + " code=" + std::to_string(code));
    if (status == TS_LAUNCH_FAILED) return;  // a new renderer would fail the same way: do not loop
    t->failed_url = t->url;
    browser->GetMainFrame()->LoadURL(ErrorPage(t->url, code, "Процесс вкладки завершился"));
  }
  bool OnCertificateError(CefRefPtr<CefBrowser>, cef_errorcode_t, const CefString&, CefRefPtr<CefSSLInfo>, CefRefPtr<CefCallback>) override {
    return false;  // never bypass TLS errors; the load fails and the error page is shown
  }

  // ---- context menu
  void OnBeforeContextMenu(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefContextMenuParams> p, CefRefPtr<CefMenuModel> m) override {
    int flags = p->GetTypeFlags();
    std::vector<std::pair<int, std::string>> items;
    if (flags & CM_TYPEFLAG_LINK) {
      items.push_back({kOpenLinkTab, "Открыть ссылку в новой вкладке"});
      items.push_back({kOpenLinkPrivate, "Открыть ссылку в приватной вкладке"});
      items.push_back({kCopyLink, "Копировать адрес ссылки"});
      items.push_back({kSaveLink, "Сохранить объект по ссылке…"});
    }
    if ((flags & CM_TYPEFLAG_MEDIA) && p->GetMediaType() == CM_MEDIATYPE_IMAGE) {
      items.push_back({kOpenImage, "Открыть изображение в новой вкладке"});
      items.push_back({kSaveImage, "Сохранить изображение…"});
      items.push_back({kCopyImageUrl, "Копировать адрес изображения"});
    } else if ((flags & CM_TYPEFLAG_MEDIA) && !p->GetSourceUrl().empty()) {
      items.push_back({kSaveMedia, "Сохранить медиафайл…"});
    }
    if ((flags & CM_TYPEFLAG_SELECTION) && !(flags & CM_TYPEFLAG_EDITABLE)) items.push_back({kSearchSelection, "Искать выделенное"});
    size_t at = 0;
    for (auto& [id, label] : items) m->InsertItemAt(at++, id, label);
    if (!items.empty()) m->InsertSeparatorAt(at);
    m->AddSeparator();
    m->AddItem(kInspect, "Исследовать элемент");
  }
  bool OnContextMenuCommand(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame>, CefRefPtr<CefContextMenuParams> p, int id, EventFlags) override {
    Tab* t = Core::Get()->tabs().ByBrowser(browser);
    NewTabOptions o;
    o.opener = t ? t->id : 0;
    o.priv = t && t->priv;
    switch (id) {
      case kOpenLinkTab: o.background = true; Core::Get()->tabs().Create(p->GetLinkUrl().ToString(), o); return true;
      case kOpenLinkPrivate: o.priv = true; Core::Get()->tabs().Create(p->GetLinkUrl().ToString(), o); return true;
      case kCopyLink: CopyTextToClipboard(p->GetLinkUrl().ToString()); return true;
      case kSaveLink: browser->GetHost()->StartDownload(p->GetLinkUrl()); return true;
      case kOpenImage: Core::Get()->tabs().Create(p->GetSourceUrl().ToString(), o); return true;
      case kSaveImage:
      case kSaveMedia: browser->GetHost()->StartDownload(p->GetSourceUrl()); return true;
      case kCopyImageUrl: CopyTextToClipboard(p->GetSourceUrl().ToString()); return true;
      case kSearchSelection: Core::Get()->tabs().Create(Core::Get()->ResolveInput(p->GetSelectionText().ToString() + " "), o); return true;
      case kInspect: OpenDevTools(browser, CefPoint(p->GetXCoord(), p->GetYCoord())); return true;
    }
    return false;
  }

  // ---- keyboard
  bool OnPreKeyEvent(CefRefPtr<CefBrowser>, const CefKeyEvent& e, CefEventHandle, bool*) override { return Shortcut(e); }

  // ---- permissions: nothing is granted silently, the shell asks the user
  bool OnRequestMediaAccessPermission(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame>, const CefString& origin, uint32_t requested,
                                      CefRefPtr<CefMediaAccessCallback> callback) override {
    Tab* t = Core::Get()->tabs().ByBrowser(browser);
    if (!t) return false;
    int id = g_next_permission++;
    g_permissions[id] = {callback, requested, nullptr, t->id};
    std::string what;
    if (requested & (CEF_MEDIA_PERMISSION_DEVICE_AUDIO_CAPTURE)) what += "микрофон ";
    if (requested & (CEF_MEDIA_PERMISSION_DEVICE_VIDEO_CAPTURE)) what += "камера ";
    if (requested & (CEF_MEDIA_PERMISSION_DESKTOP_AUDIO_CAPTURE | CEF_MEDIA_PERMISSION_DESKTOP_VIDEO_CAPTURE)) what += "захват экрана ";
    Core::Get()->Emit("permission", {{"id", id}, {"tab", t->id}, {"origin", origin.ToString()}, {"what", rb::Trim(what)}});
    return true;
  }
  bool OnShowPermissionPrompt(CefRefPtr<CefBrowser> browser, uint64_t, const CefString& origin, uint32_t requested,
                              CefRefPtr<CefPermissionPromptCallback> callback) override {
    Tab* t = Core::Get()->tabs().ByBrowser(browser);
    if (!t) return false;
    int id = g_next_permission++;
    g_permissions[id] = {nullptr, 0, callback, t->id};
    std::string what;
    if (requested & CEF_PERMISSION_TYPE_GEOLOCATION) what += "геолокация ";
    if (requested & CEF_PERMISSION_TYPE_NOTIFICATIONS) what += "уведомления ";
    if (requested & CEF_PERMISSION_TYPE_CLIPBOARD) what += "буфер обмена ";
    if (requested & (CEF_PERMISSION_TYPE_MIC_STREAM | CEF_PERMISSION_TYPE_CAMERA_STREAM)) what += "камера/микрофон ";
    if (what.empty()) what = "особое разрешение (" + std::to_string(requested) + ")";
    Core::Get()->Emit("permission", {{"id", id}, {"tab", t->id}, {"origin", origin.ToString()}, {"what", rb::Trim(what)}});
    return true;
  }

  // ---- find
  void OnFindResult(CefRefPtr<CefBrowser>, int, int count, const CefRect&, int active, bool final_update) override {
    if (final_update) Core::Get()->Emit("find", {{"count", count}, {"active", active}});
  }

 private:
  IMPLEMENT_REFCOUNTING(TabClient);
};

// Client for the shell views (top bar, sidebar): locked to rb://app, no web content ever.
class UiClient : public CefClient,
                 public CefLifeSpanHandler,
                 public CefRequestHandler,
                 public CefDragHandler,
                 public CefContextMenuHandler,
                 public CefKeyboardHandler {
 public:
  CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override { return this; }
  CefRefPtr<CefRequestHandler> GetRequestHandler() override { return this; }
  CefRefPtr<CefDragHandler> GetDragHandler() override { return this; }
  CefRefPtr<CefContextMenuHandler> GetContextMenuHandler() override { return this; }
  CefRefPtr<CefKeyboardHandler> GetKeyboardHandler() override { return this; }

  bool OnProcessMessageReceived(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefProcessId source,
                                CefRefPtr<CefProcessMessage> message) override {
    return Core::Get()->router()->OnProcessMessageReceived(browser, frame, source, message);
  }
  void OnAfterCreated(CefRefPtr<CefBrowser> browser) override { Core::Get()->RegisterUiBrowser(browser); }
  bool DoClose(CefRefPtr<CefBrowser>) override { return true; }  // shell views are destroyed by the window code
  void OnBeforeClose(CefRefPtr<CefBrowser> browser) override {
    Core::Get()->router()->OnBeforeClose(browser);
    Core::Get()->UnregisterUiBrowser(browser);
  }
  bool OnBeforePopup(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, int, const CefString&, const CefString&, cef_window_open_disposition_t, bool,
                     const CefPopupFeatures&, CefWindowInfo&, CefRefPtr<CefClient>&, CefBrowserSettings&, CefRefPtr<CefDictionaryValue>&,
                     bool*) override {
    return true;
  }
  bool OnBeforeBrowse(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefRefPtr<CefRequest> request, bool, bool) override {
    Core::Get()->router()->OnBeforeBrowse(browser, frame);
    return !rb::StartsWith(request->GetURL().ToString(), "rb://app/");
  }
  void OnRenderProcessTerminated(CefRefPtr<CefBrowser> browser, TerminationStatus status, int, const CefString&) override {
    Core::Get()->router()->OnRenderProcessTerminated(browser);
    if (status != TS_LAUNCH_FAILED && !Core::Get()->shutting_down()) browser->Reload();
  }
  void OnDraggableRegionsChanged(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, const std::vector<CefDraggableRegion>& regions) override {
    if (frame->GetURL().ToString().find("role=top") != std::string::npos) Core::Get()->window()->SetDraggableRegions(regions);
  }
  void OnBeforeContextMenu(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefContextMenuParams> p, CefRefPtr<CefMenuModel> m) override {
    if (!(p->GetTypeFlags() & CM_TYPEFLAG_EDITABLE)) m->Clear();  // keep cut/copy/paste in the address bar only
  }
  bool OnPreKeyEvent(CefRefPtr<CefBrowser>, const CefKeyEvent& e, CefEventHandle, bool*) override { return Shortcut(e); }

 private:
  IMPLEMENT_REFCOUNTING(UiClient);
};

}  // namespace

CefRefPtr<CefClient> CreateTabClient() { return new TabClient; }
CefRefPtr<CefClient> CreateUiClient() { return new UiClient; }

void AnswerPermission(int id, bool allow) {
  auto it = g_permissions.find(id);
  if (it == g_permissions.end()) return;
  if (it->second.media) {
    if (allow) it->second.media->Continue(it->second.media_requested);
    else it->second.media->Cancel();
  } else if (it->second.prompt) {
    it->second.prompt->Continue(allow ? CEF_PERMISSION_RESULT_ACCEPT : CEF_PERMISSION_RESULT_DENY);
  }
  g_permissions.erase(it);
}

void CopyTextToClipboard(const std::string& utf8) {
  std::wstring w = rb::Utf8ToWide(utf8);
  if (!OpenClipboard(nullptr)) return;
  EmptyClipboard();
  HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t));
  if (h) {
    memcpy(GlobalLock(h), w.c_str(), (w.size() + 1) * sizeof(wchar_t));
    GlobalUnlock(h);
    SetClipboardData(CF_UNICODETEXT, h);
  }
  CloseClipboard();
}

bool RunCommand(const std::string& c) {
  Core* core = Core::Get();
  TabManager& tabs = core->tabs();
  Tab* t = tabs.Active();
  CefRefPtr<CefBrowser> b = t ? t->browser : nullptr;
  auto open = [&](const char* url) {
    NewTabOptions o;
    tabs.Create(url, o);
    return true;
  };
  auto step = [&](int d) { tabs.Step(d); return true; };
  if (c == "new-tab") { open("rb://app/home.html"); core->window()->FocusAddressBar(); return true; }
  if (c == "new-private-tab") { NewTabOptions o; o.priv = true; tabs.Create("about:blank", o); core->window()->FocusAddressBar(); return true; }
  if (c == "close-tab") { if (t) tabs.Close(t->id); return true; }
  if (c == "reopen-tab") { tabs.ReopenClosed(); return true; }
  if (c == "next-tab") return step(1);
  if (c == "prev-tab") return step(-1);
  if (c == "focus-address") { core->window()->FocusAddressBar(); return true; }
  if (c == "history") return open("rb://app/history.html");
  if (c == "downloads") return open("rb://app/downloads.html");
  if (c == "bookmarks") return open("rb://app/bookmarks.html");
  if (c == "settings") return open("rb://app/settings.html");
  if (c == "resources") return open("rb://app/resources.html");
  if (c == "mediagallery") return open("rb://app/mediagallery.html");
  if (c == "proxyhead") return open("rb://app/proxyhead.html");
  if (c == "about") return open("rb://app/about.html");
  if (c == "home") { if (t) tabs.Navigate(t->id, core->settings().Get<std::string>("ui.homepage")); return true; }
  if (c == "customize-ui" || c == "tab-search" || c == "network-center") { core->Emit("command", {{"name", c}}); return true; }
  if (c == "ui-reset") { core->ui()->Reset(); return true; }
  if (rb::StartsWith(c, "wm-")) { tabs.SetWm({{"mode", c.substr(3)}}); return true; }
  if (c == "pane-next" || c == "pane-prev") {
    Workspace& w = tabs.ws();
    const int n = static_cast<int>(w.panes.size());
    if (n > 1) tabs.Focus((w.focus + n + (c == "pane-next" ? 1 : -1)) % n);
    return true;
  }
  if (c == "ws-next" || c == "ws-prev") {
    auto& list = tabs.workspaces();
    for (size_t i = 0; i < list.size(); ++i)
      if (list[i].id == tabs.ws().id) {
        tabs.SwitchWorkspace(list[(i + list.size() + (c == "ws-next" ? 1 : list.size() - 1)) % list.size()].id);
        break;
      }
    return true;
  }
  if (c == "bookmark") { core->Emit("command", {{"name", "bookmark"}}); return true; }
  if (c == "find") { core->Emit("command", {{"name", "find"}}); core->window()->FocusAddressBar(); return true; }
  if (c == "fullscreen") { auto w = core->window()->window(); if (w) w->SetFullscreen(!w->IsFullscreen()); return true; }
  if (c == "close-window") { auto w = core->window()->window(); if (w) w->Close(); return true; }
  if (!b) return c == "reload" || c == "back" || c == "forward";
  if (c == "reload") { if (!t->failed_url.empty()) tabs.Navigate(t->id, t->failed_url); else b->Reload(); return true; }
  if (c == "hard-reload") { b->ReloadIgnoreCache(); return true; }
  if (c == "stop") { b->StopLoad(); return true; }
  if (c == "back") { if (b->CanGoBack()) b->GoBack(); return true; }
  if (c == "forward") { if (b->CanGoForward()) b->GoForward(); return true; }
  if (c == "devtools") { OpenDevTools(b); return true; }
  if (c == "print") { b->GetHost()->Print(); return true; }
  if (c == "zoom-in") { b->GetHost()->Zoom(CEF_ZOOM_COMMAND_IN); return true; }
  if (c == "zoom-out") { b->GetHost()->Zoom(CEF_ZOOM_COMMAND_OUT); return true; }
  if (c == "zoom-reset") { b->GetHost()->Zoom(CEF_ZOOM_COMMAND_RESET); return true; }
  return false;
}

}  // namespace rbapp
