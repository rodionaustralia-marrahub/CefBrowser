#include "net/http_detail.h"

namespace rb::net::detail {
std::optional<HttpUrl> ParseHttpUrl(std::string_view url) {
  for (unsigned char c : url)
    if (c <= 32 || c == 127 || c == '\\' || c == '#') return {};
  const auto colon = url.find("://");
  if (colon == url.npos) return {};
  const auto scheme = url.substr(0, colon);
  const bool secure = IEquals(scheme, "https");
  if (!secure && !IEquals(scheme, "http")) return {};
  url.remove_prefix(colon + 3);
  const auto end = url.find_first_of("/?");
  auto endpoint = ParseEndpoint(url.substr(0, end), secure ? 443 : 80);
  if (!endpoint) return {};
  std::string resource = end == url.npos ? "/" : std::string(url.substr(end));
  if (resource.front() == '?') resource.insert(0, 1, '/');
  return HttpUrl{std::move(*endpoint), std::move(resource), secure};
}

bool WinHttpError(std::string* error, const char* operation) {
  const auto code = GetLastError();
  return Fail(error, std::string(operation) + " failed (" + std::to_string(code) + ")");
}

HttpHandles::~HttpHandles() {
  if (request) WinHttpCloseHandle(request);
  if (connection) WinHttpCloseHandle(connection);
  if (session) WinHttpCloseHandle(session);
}

bool HttpHandles::Open(const HttpUrl& url, std::string_view proxy, int timeout_ms,
                       const wchar_t* method, std::string* error) {
  if (timeout_ms <= 0) return Fail(error, "Timeout must be positive");
  if (!proxy.empty() && !ParseEndpoint(proxy)) return Fail(error, "Proxy must be host:port");
  auto proxy_name = Utf8ToWide(proxy);
  session = WinHttpOpen(L"CefBrowser/Probe",
                       proxy.empty() ? WINHTTP_ACCESS_TYPE_NO_PROXY : WINHTTP_ACCESS_TYPE_NAMED_PROXY,
                       proxy.empty() ? WINHTTP_NO_PROXY_NAME : proxy_name.c_str(),
                       WINHTTP_NO_PROXY_BYPASS, 0);
  if (!session) return WinHttpError(error, "WinHttpOpen");
  if (!WinHttpSetTimeouts(session, timeout_ms, timeout_ms, timeout_ms, timeout_ms))
    return WinHttpError(error, "WinHttpSetTimeouts");
  auto host = Utf8ToWide(url.server.host);
  auto resource = Utf8ToWide(url.resource);
  connection = WinHttpConnect(session, host.c_str(), static_cast<INTERNET_PORT>(url.server.port), 0);
  if (!connection) return WinHttpError(error, "WinHttpConnect");
  request = WinHttpOpenRequest(connection, method, resource.c_str(), nullptr,
                               WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                               url.secure ? WINHTTP_FLAG_SECURE : 0);
  if (!request) return WinHttpError(error, "WinHttpOpenRequest");
  // No keep-alive: a probe must open its own connection. A pooled one skips the TCP/TLS handshake,
  // which is exactly what a route or a DPI strategy is being judged on (seen live: 8 ms "probes").
  DWORD disabled = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION | WINHTTP_DISABLE_KEEP_ALIVE;
  if (!WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof disabled))
    return WinHttpError(error, "WinHttpSetOption");
  return true;
}

bool HttpHandles::Status(int& status, std::string* error) const {
  DWORD code = 0, size = sizeof code;
  if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                           WINHTTP_HEADER_NAME_BY_INDEX, &code, &size, WINHTTP_NO_HEADER_INDEX))
    return WinHttpError(error, "WinHttpQueryHeaders");
  status = static_cast<int>(code);
  return true;
}
}
