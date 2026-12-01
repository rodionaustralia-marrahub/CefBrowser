#include "net/detail.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <bcrypt.h>

#include <charconv>

namespace rb::net::detail {
bool Fail(std::string* error, std::string_view message) {
  if (error) *error = message;
  return false;
}

std::string NewId() {
  uint8_t bytes[16];
  if (BCryptGenRandom(nullptr, bytes, sizeof bytes, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
    return {};
  return ToHex(bytes, sizeof bytes);
}

bool IpLiteral(std::string_view value, bool ipv6) {
  if (value.find('\0') != value.npos) return false;
  IN6_ADDR address{};
  return InetPtonA(ipv6 ? AF_INET6 : AF_INET, std::string(value).c_str(), &address) == 1;
}

bool Hostname(std::string_view value) {
  if (EndsWith(value, ".")) value.remove_suffix(1);
  if (value.empty() || value.size() > 253) return false;
  for (const auto& label : Split(value, '.', true)) {
    if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-')
      return false;
    for (const unsigned char c : label)
      if (!(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') &&
          !(c >= '0' && c <= '9') && c != '-' && c != '_')
        return false;
  }
  return true;
}

std::optional<Endpoint> ParseEndpoint(std::string_view authority, int default_port) {
  std::string_view host, port;
  bool explicit_port = false;
  if (StartsWith(authority, "[")) {
    auto end = authority.find(']');
    if (end == authority.npos) return {};
    host = authority.substr(1, end - 1);
    if (!IpLiteral(host, true)) return {};
    authority.remove_prefix(end + 1);
    if (!authority.empty()) {
      if (authority.front() != ':') return {};
      explicit_port = true;
      port = authority.substr(1);
    }
  } else {
    auto colon = authority.find(':');
    host = authority.substr(0, colon);
    if (!Hostname(host)) return {};
    if (colon != authority.npos) {
      explicit_port = true;
      port = authority.substr(colon + 1);
    }
  }
  int number = default_port;
  if (explicit_port) {
    if (port.empty()) return {};
    auto end = port.data() + port.size();
    auto result = std::from_chars(port.data(), end, number);
    if (result.ec != std::errc{} || result.ptr != end) return {};
  }
  if (number < 1 || number > 65535) return {};
  return Endpoint{std::string(host), number};
}
}
