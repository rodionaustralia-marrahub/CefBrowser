#include <winsock2.h>
#include <ws2tcpip.h>

#include "update/manifest.h"
#include "update/manifest_detail.h"
#include "update/crypto_detail.h"
#include "update/sig.h"
#include "common/util.h"
#include "json.hpp"

#include <winhttp.h>
#include <algorithm>
#include <charconv>
#include <limits>

namespace rb::update {
namespace detail {
bool ValidVersion(std::string_view version) {
  if (version.empty() || version.front() == '.' || version.back() == '.') return false;
  bool previous_dot = false;
  for (const char c : version) {
    if (c == '.') {
      if (previous_dot) return false;
    } else if (c < '0' || c > '9') {
      return false;
    }
    previous_dot = c == '.';
  }
  return true;
}

bool ValidSha256(std::string_view value) {
  return value.size() == 64 && std::all_of(value.begin(), value.end(), [](char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
  });
}
}

namespace {
std::string_view TakeComponent(std::string_view& version) {
  const auto dot = version.find('.');
  auto component = version.substr(0, dot);
  version = dot == version.npos ? std::string_view{} : version.substr(dot + 1);
  const auto nonzero = component.find_first_not_of('0');
  return nonzero == component.npos ? std::string_view{} : component.substr(nonzero);
}

bool ValidAuthority(std::string_view authority) {
  if (authority.empty() || authority.find('@') != authority.npos) return false;
  size_t colon;
  if (authority.front() == '[') {
    const auto bracket = authority.find(']');
    if (bracket == authority.npos || bracket == 1) return false;
    IN6_ADDR address{};
    if (InetPtonA(AF_INET6, std::string(authority.substr(1, bracket - 1)).c_str(), &address) != 1)
      return false;
    if (bracket + 1 == authority.size()) return true;
    colon = bracket + 1;
    if (authority[colon] != ':') return false;
  } else {
    colon = authority.find(':');
    auto host = authority.substr(0, colon);
    if (EndsWith(host, ".")) host.remove_suffix(1);
    if (host.empty() || host.size() > 253 ||
        host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != host.npos)
      return false;
    for (const auto& label : Split(host, '.', true))
      if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-')
        return false;
    if (colon == authority.npos) return true;
  }
  auto port = authority.substr(colon + 1);
  unsigned value = 0;
  if (port.empty()) return false;
  const auto end = port.data() + port.size();
  const auto parsed = std::from_chars(port.data(), end, value);
  return parsed.ec == std::errc{} && parsed.ptr == end && value >= 1 && value <= 65535;
}

bool ValidPackageUrl(std::string_view url, bool allow_loopback_http) {
  if (url.empty() || url.size() > 8192) return false;
  for (unsigned char c : url)
    if (c <= 32 || c == 127 || c == '\\' || c == '#') return false;
  const auto separator = url.find("://");
  if (separator == url.npos) return false;
  auto authority = url.substr(separator + 3);
  authority = authority.substr(0, authority.find_first_of("/?"));
  if (!ValidAuthority(authority)) return false;
  const auto wide = Utf8ToWide(url);
  URL_COMPONENTS parts{};
  parts.dwStructSize = sizeof parts;
  parts.dwHostNameLength = static_cast<DWORD>(-1);
  if (!WinHttpCrackUrl(wide.c_str(), static_cast<DWORD>(wide.size()), 0, &parts) ||
      !parts.dwHostNameLength) return false;
  if (parts.nScheme == INTERNET_SCHEME_HTTPS) return true;
  if (!allow_loopback_http || parts.nScheme != INTERNET_SCHEME_HTTP) return false;
  const auto host = authority.substr(0, authority.find(':'));
  return host == "127.0.0.1" || IEquals(host, "localhost");
}
}

int CompareVersions(std::string_view a, std::string_view b) {
  const bool a_valid = detail::ValidVersion(a), b_valid = detail::ValidVersion(b);
  if (!a_valid || !b_valid) return static_cast<int>(a_valid) - static_cast<int>(b_valid);
  while (!a.empty() || !b.empty()) {
    const auto lhs = TakeComponent(a), rhs = TakeComponent(b);
    if (lhs.size() != rhs.size()) return lhs.size() < rhs.size() ? -1 : 1;
    if (lhs != rhs) return lhs < rhs ? -1 : 1;
  }
  return 0;
}

bool IsNewer(const Manifest& manifest, std::string_view current_version) {
  return detail::ValidVersion(current_version) && CompareVersions(manifest.version, current_version) > 0;
}

bool ParseAndVerify(std::string_view envelope, std::string_view pub_b64,
                    Manifest* manifest, std::string* error, const ManifestOptions& options) {
  if (error) error->clear();
  if (!manifest) return detail::Error(error, "Manifest output is required");
  try {
    const auto root = nlohmann::json::parse(envelope);
    const auto& text = root.at("manifest").get_ref<const std::string&>();
    const auto& signature = root.at("sig").get_ref<const std::string&>();
    if (!Verify(pub_b64, text, signature)) return detail::Error(error, "Invalid manifest signature");

    const auto data = nlohmann::json::parse(text);
    const auto& size = data.at("size");
    const auto& published = data.at("published");
    if (!size.is_number_integer() || size <= 0 || !published.is_number_integer() || published < 0 ||
        (published.is_number_unsigned() &&
         published.get<uint64_t>() > static_cast<uint64_t>((std::numeric_limits<int64_t>::max)())))
      return detail::Error(error, "Invalid manifest size or publication time");
    Manifest result{data.at("product").get<std::string>(), data.at("version").get<std::string>(),
                    data.at("channel").get<std::string>(), data.at("url").get<std::string>(),
                    size.get<uint64_t>(), data.at("sha256").get<std::string>(),
                    data.at("notes").get<std::string>(), published.get<int64_t>()};
    if (result.product != "CefBrowser") return detail::Error(error, "Unexpected update product");
    const std::string_view current = options.current_version.empty() ? RB_VERSION : options.current_version;
    if (!detail::ValidVersion(result.version) || !detail::ValidVersion(current))
      return detail::Error(error, "Invalid update version");
    if (CompareVersions(result.version, current) < 0) return detail::Error(error, "Update is a downgrade");
    if (result.channel.empty()) return detail::Error(error, "Missing update channel");
    if (!ValidPackageUrl(result.url, options.allow_loopback_http))
      return detail::Error(error, "Invalid HTTPS update URL");
    if (!detail::ValidSha256(result.sha256)) return detail::Error(error, "Invalid update SHA-256");
    result.sha256 = ToLower(std::move(result.sha256));
    *manifest = std::move(result);
    return true;
  } catch (...) {
    return detail::Error(error, "Malformed update envelope or manifest JSON");
  }
}
}
