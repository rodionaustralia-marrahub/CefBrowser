#pragma once
#include "net/proxy_profile.h"

namespace rb::net {
struct XrayOptions {
  int socks_port = 0;
  int http_port = 0;
  std::string log_level = "warning";
};

bool ValidateForXray(const ProxyProfile& profile, std::string* error = nullptr);
// Returns an empty string on invalid options or profile. The JSON contains credentials.
std::string BuildXrayConfig(const ProxyProfile& profile, const XrayOptions& options);
}
