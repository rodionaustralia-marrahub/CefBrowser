// IPC between the browser's own pages (rb://app/...) and the browser process.
// JS: rb.call("cmd", {args}) -> Promise.  Web content has no access (no cefQuery outside rb://app).
#pragma once
#include <functional>
#include <unordered_map>

#include "core.h"

namespace rbapp {

struct Call {
  json args;
  CefRefPtr<CefBrowser> browser;
  int64_t tab_id = 0;  // tab hosting the calling page, 0 for the shell
  CefRefPtr<CefMessageRouterBrowserSide::Callback> cb;
  // Both may be called from any thread.
  void Ok(const json& value = json::object()) const;
  void Fail(const std::string& message) const;
};

// Native open/save/folder dialog owned by |browser|'s window.
void RunFileDialog(CefRefPtr<CefBrowser> browser, cef_file_dialog_mode_t mode, const std::string& title, const std::string& default_name,
                   std::function<void(const std::vector<CefString>&)> fn);

class Ipc : public CefMessageRouterBrowserSide::Handler {
 public:
  using Fn = std::function<void(const Call&)>;
  Ipc();
  void On(const std::string& cmd, Fn fn) { handlers_[cmd] = std::move(fn); }
  bool OnQuery(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, int64_t query_id, const CefString& request, bool persistent,
               CefRefPtr<Callback> callback) override;

 private:
  void RegisterCore();
  std::unordered_map<std::string, Fn> handlers_;
};

void RegisterWmIpc(Ipc* ipc);  // wm.cc

}  // namespace rbapp
