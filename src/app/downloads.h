#pragma once
#include <map>

#include "core.h"
#include "include/cef_download_handler.h"

namespace rbapp {

class Downloads {
 public:
  Downloads();
  CefRefPtr<CefDownloadHandler> handler() { return handler_; }
  // Called by the handler (UI thread).
  void OnUpdated(CefRefPtr<CefBrowser> browser, CefRefPtr<CefDownloadItem> item, CefRefPtr<CefDownloadItemCallback> cb);
  std::filesystem::path TargetPath(const std::string& suggested_name);

 private:
  struct Live {
    CefRefPtr<CefDownloadItemCallback> cb;
    int64_t tab_id = 0;
    int64_t last_emit_ms = 0;
  };
  CefRefPtr<CefDownloadHandler> handler_;
  std::map<uint32_t, Live> live_;
};

}  // namespace rbapp
