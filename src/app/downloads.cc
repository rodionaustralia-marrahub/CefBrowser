#include "downloads.h"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

#include "common/util.h"
#include "ipc.h"
#include "store/db.h"
#include "store/settings.h"

namespace rbapp {

namespace {

json RowJson(const rb::store::DownloadRow& r) {
  static const char* names[] = {"in_progress", "paused", "complete", "cancelled", "interrupted"};
  return {{"id", r.id}, {"url", r.url}, {"path", r.path}, {"mime", r.mime}, {"total", r.total}, {"received", r.received},
          {"state", names[static_cast<int>(r.state)]}, {"started", r.started}, {"ended", r.ended}, {"error", r.error}};
}

class Handler : public CefDownloadHandler {
 public:
  explicit Handler(Downloads* d) : d_(d) {}
  bool OnBeforeDownload(CefRefPtr<CefBrowser>, CefRefPtr<CefDownloadItem>, const CefString& suggested_name,
                        CefRefPtr<CefBeforeDownloadCallback> callback) override {
    bool ask = Core::Get()->settings().Get<bool>("downloads.ask_where");
    callback->Continue(d_->TargetPath(suggested_name.ToString()).wstring(), ask);
    return true;
  }
  void OnDownloadUpdated(CefRefPtr<CefBrowser> browser, CefRefPtr<CefDownloadItem> item, CefRefPtr<CefDownloadItemCallback> cb) override {
    d_->OnUpdated(browser, item, cb);
  }

 private:
  Downloads* d_;
  IMPLEMENT_REFCOUNTING(Handler);
};

}  // namespace

std::filesystem::path Downloads::TargetPath(const std::string& suggested) {
  std::filesystem::path dir = rb::Utf8ToWide(Core::Get()->settings().Get<std::string>("downloads.dir"));
  if (dir.empty()) {
    PWSTR p = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &p))) dir = p;
    CoTaskMemFree(p);
  }
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  std::filesystem::path name = rb::Utf8ToWide(rb::SanitizeFileName(suggested.empty() ? "download" : suggested));
  std::filesystem::path target = dir / name;
  for (int i = 2; std::filesystem::exists(target, ec) && i < 10000; ++i)  // never overwrite an existing file
    target = dir / (name.stem().wstring() + L" (" + std::to_wstring(i) + L")" + name.extension().wstring());
  return target;
}

void Downloads::OnUpdated(CefRefPtr<CefBrowser> browser, CefRefPtr<CefDownloadItem> item, CefRefPtr<CefDownloadItemCallback> cb) {
  uint32_t id = item->GetId();
  bool is_new = !live_.count(id);
  Live& l = live_[id];
  l.cb = cb;
  TabManager& tabs = Core::Get()->tabs();
  if (is_new) {
    if (Tab* t = tabs.ByBrowser(browser)) {
      l.tab_id = t->id;
      ++t->downloads;  // protects the tab from freeze/discard while it downloads
    }
  }
  rb::store::DownloadRow r;
  r.id = id;
  r.url = item->GetURL().ToString();
  r.path = item->GetFullPath().ToString();
  r.mime = item->GetMimeType().ToString();
  r.total = item->GetTotalBytes();
  r.received = item->GetReceivedBytes();
  r.started = item->GetStartTime().val / 1000000 - 11644473600LL;  // Windows epoch (microseconds) -> Unix seconds
  using S = rb::store::DownloadState;
  r.state = item->IsComplete() ? S::complete : item->IsCanceled() ? S::cancelled : item->IsInterrupted() ? S::interrupted
                               : item->IsPaused() ? S::paused : S::in_progress;
  bool finished = r.state == S::complete || r.state == S::cancelled || r.state == S::interrupted;
  if (finished) {
    r.ended = rb::NowSec();
    if (r.state == S::interrupted) r.error = "interrupt reason " + std::to_string(item->GetInterruptReason());
    if (Tab* t = tabs.ById(l.tab_id); t && t->downloads > 0) --t->downloads;
    live_.erase(id);
  }
  int64_t now = rb::NowMs();
  if (!finished && !is_new && now - l.last_emit_ms < 500) return;  // throttle progress writes
  if (!finished) l.last_emit_ms = now;
  Core::Get()->PostStore([r] { Core::Get()->db().UpsertDownload(r); });
  Core::Get()->Emit("downloads", RowJson(r));
}

Downloads::Downloads() {
  handler_ = new Handler(this);
  Core* core = Core::Get();
  Ipc* ipc = core->ipc();
  ipc->On("downloads.list", [core](const Call& c) {
    core->PostStore([=] {
      json a = json::array();
      for (auto& r : core->db().ListDownloads()) a.push_back(RowJson(r));
      c.Ok({{"items", a}});
    });
  });
  ipc->On("downloads.action", [this, core](const Call& c) {
    uint32_t id = c.args.value("id", 0u);
    std::string a = c.args.value("action", "");
    auto it = live_.find(id);
    if (a == "cancel" || a == "pause" || a == "resume") {
      if (it == live_.end()) return c.Fail("загрузка уже завершена");
      if (a == "cancel") it->second.cb->Cancel();
      else if (a == "pause") it->second.cb->Pause();
      else it->second.cb->Resume();
      return c.Ok();
    }
    if (a == "clear") {
      core->PostStore([=] { core->db().ClearFinishedDownloads(); c.Ok(); });
      return;
    }
    core->PostStore([=] {
      for (auto& r : core->db().ListDownloads()) {
        if (r.id != id) continue;
        std::wstring path = rb::Utf8ToWide(r.path);
        if (a == "remove") {
          core->db().RemoveDownload(id);  // the file itself stays where the user saved it
        } else if (a == "show") {
          ShellExecuteW(nullptr, L"open", L"explorer.exe", (L"/select,\"" + path + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
        } else if (a == "open") {
          ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
        return c.Ok();
      }
      c.Fail("нет такой загрузки");
    });
  });
  ipc->On("downloads.start", [core](const Call& c) {
    Tab* t = core->tabs().Active();
    if (!t || !t->browser) return c.Fail("нет активной вкладки");
    t->browser->GetHost()->StartDownload(c.args.value("url", ""));
    c.Ok();
  });
}

}  // namespace rbapp
