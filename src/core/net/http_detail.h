#pragma once
#include "net/detail.h"

#include <windows.h>
#include <winhttp.h>

namespace rb::net::detail {
struct HttpUrl {
  Endpoint server;
  std::string resource;
  bool secure;
};

std::optional<HttpUrl> ParseHttpUrl(std::string_view url);

struct HttpHandles {
  HINTERNET session = nullptr, connection = nullptr, request = nullptr;
  ~HttpHandles();
  HttpHandles() = default;
  HttpHandles(const HttpHandles&) = delete;
  HttpHandles& operator=(const HttpHandles&) = delete;

  bool Open(const HttpUrl& url, std::string_view proxy, int timeout_ms,
            const wchar_t* method, std::string* error);
  bool Status(int& status, std::string* error) const;
};
bool WinHttpError(std::string* error, const char* operation);
}
