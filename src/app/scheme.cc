// rb:// scheme: rb://app/<file> serves the browser's own UI from <exe>/ui,
// rb://cache/<id> streams a cached resource to the media gallery.
#include "scheme.h"

#include "cache_engine.h"
#include "common/util.h"
#include "core.h"
#include "include/cef_parser.h"
#include "include/cef_scheme.h"
#include "include/wrapper/cef_stream_resource_handler.h"

namespace rbapp {

namespace {

const char kCsp[] =
    "default-src 'self'; script-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self' rb: data: https: http:; "
    "media-src rb:; connect-src 'self'; object-src 'none'; base-uri 'none'; form-action 'none'";

std::string MimeFor(const std::filesystem::path& p) {
  std::string e = rb::ToLower(rb::WideToUtf8(p.extension().wstring()));
  if (e == ".html") return "text/html";
  if (e == ".js") return "text/javascript";
  if (e == ".css") return "text/css";
  if (e == ".svg") return "image/svg+xml";
  if (e == ".png") return "image/png";
  if (e == ".ico") return "image/x-icon";
  if (e == ".json") return "application/json";
  return "application/octet-stream";
}

class Factory : public CefSchemeHandlerFactory {
 public:
  CefRefPtr<CefResourceHandler> Create(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, const CefString&, CefRefPtr<CefRequest> request) override {
    CefURLParts parts;
    if (!CefParseURL(request->GetURL(), parts)) return nullptr;
    std::string host = CefString(&parts.host).ToString();
    std::string path = rb::UrlDecode(CefString(&parts.path).ToString());
    if (host == "cache") {
      // Only the browser's own pages may read cache blobs.
      std::string from = frame ? frame->GetURL().ToString() : "";
      std::string ref = request->GetReferrerURL().ToString();
      if (!rb::StartsWith(from, "rb://app/") && !rb::StartsWith(ref, "rb://app/")) return nullptr;
      int64_t id = _atoi64(path.c_str() + (path.empty() ? 0 : 1));
      return Core::Get()->cache() ? Core::Get()->cache()->CreateEntryHandler(id, request) : nullptr;
    }
    if (host != "app") return nullptr;
    if (path.empty() || path == "/") path = "/home.html";
    if (path.find("..") != std::string::npos || path.find('\\') != std::string::npos || path.find(':') != std::string::npos) return nullptr;
    std::filesystem::path file = GetPaths().exe_dir / "ui" / rb::Utf8ToWide(path.substr(1));
    CefRefPtr<CefStreamReader> stream = CefStreamReader::CreateForFile(file.wstring());
    if (!stream) return nullptr;
    CefResponse::HeaderMap h;
    h.insert({"Content-Security-Policy", kCsp});
    h.insert({"Cache-Control", "no-store"});
    h.insert({"X-Content-Type-Options", "nosniff"});
    return new CefStreamResourceHandler(200, "OK", MimeFor(file), h, stream);
  }
  IMPLEMENT_REFCOUNTING(Factory);
};

}  // namespace

void RegisterSchemes(CefRefPtr<CefRequestContext> context) {
  context->RegisterSchemeHandlerFactory("rb", "", new Factory);
}

}  // namespace rbapp
