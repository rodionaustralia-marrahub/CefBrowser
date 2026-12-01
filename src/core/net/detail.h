#pragma once
#include "common/util.h"

namespace rb::net::detail {
bool Fail(std::string* error, std::string_view message);
std::string NewId();
bool IpLiteral(std::string_view value, bool ipv6);
bool Hostname(std::string_view value);
struct Endpoint {
  std::string host;
  int port = 0;
};
// IPv6 must be bracketed in an authority. A zero default requires a port.
std::optional<Endpoint> ParseEndpoint(std::string_view authority, int default_port = 0);
}
