#include "net/proxy_profile.h"
#include "net/detail.h"
#include "net/profile_detail.h"
#include "net/secrets.h"

#include <algorithm>
#include <cctype>

namespace rb::net {
using nlohmann::json;
namespace detail {
bool Uuid(std::string_view value) {
  if (value.size() != 36) return false;
  for (size_t i = 0; i < value.size(); ++i) {
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (value[i] != '-') return false;
    } else if (!std::isxdigit(static_cast<unsigned char>(value[i]))) {
      return false;
    }
  }
  return true;
}

bool ValidateEndpoint(const ProxyProfile& p, std::string* error) {
  if (p.port < 1 || p.port > 65535) return Fail(error, "Port must be in 1..65535");
  if (!Hostname(p.address) && !IpLiteral(p.address, true)) return Fail(error, "Invalid host");
  if (p.protocol == Protocol::Vless && !Uuid(p.user)) return Fail(error, "Invalid VLESS UUID");
  if (p.protocol == Protocol::Shadowsocks && (p.user.empty() || p.secret.empty()))
    return Fail(error, "Shadowsocks requires a method and password");
  if ((p.protocol == Protocol::Http || p.protocol == Protocol::Socks5) &&
      p.user.empty() && !p.secret.empty()) return Fail(error, "Password requires a username");
  return true;
}

std::string_view ProtocolName(Protocol protocol) {
  switch (protocol) {
    case Protocol::Vless: return "vless";
    case Protocol::Shadowsocks: return "shadowsocks";
    case Protocol::Socks5: return "socks";
    case Protocol::Http: return "http";
  }
  return {};
}
}

namespace {
std::optional<Protocol> ParseProtocol(std::string_view scheme) {
  if (scheme == "vless") return Protocol::Vless;
  if (scheme == "ss" || scheme == "shadowsocks") return Protocol::Shadowsocks;
  if (scheme == "socks" || scheme == "socks5") return Protocol::Socks5;
  if (scheme == "http" || scheme == "https") return Protocol::Http;
  return {};
}

bool UriScheme(std::string_view scheme) {
  return scheme == "vless" || scheme == "ss" || scheme == "socks" ||
         scheme == "socks5" || scheme == "http" || scheme == "https";
}

void ReadParams(std::string_view query, ProxyProfile& p) {
  for (const auto& part : Split(query, '&')) {
    auto equals = part.find('=');
    p.params[UrlDecode(std::string_view(part).substr(0, equals))] =
        equals == part.npos ? "" : UrlDecode(std::string_view(part).substr(equals + 1));
  }
}

bool ReadCredentials(std::string_view raw, ProxyProfile& p, bool decoded) {
  const auto colon = raw.find(':');
  if (p.protocol == Protocol::Vless) {
    p.user = UrlDecode(raw);
    return detail::Uuid(p.user);
  }
  if (colon != raw.npos) {
    p.user = decoded ? std::string(raw.substr(0, colon)) : UrlDecode(raw.substr(0, colon));
    p.secret = decoded ? std::string(raw.substr(colon + 1)) : UrlDecode(raw.substr(colon + 1));
    return !p.user.empty();
  }
  if (decoded || p.protocol == Protocol::Http) {
    if (p.protocol == Protocol::Shadowsocks) return false;
    p.user = decoded ? std::string(raw) : UrlDecode(raw);
    return !p.user.empty();
  }
  auto clear = UrlDecode(raw);
  const auto binary = Base64Decode(clear);
  if (binary && binary->find(':') != binary->npos) return ReadCredentials(*binary, p, true);
  if (p.protocol == Protocol::Shadowsocks) return false;
  p.user = std::move(clear);
  return !p.user.empty();
}

void CopyParam(const json& from, const char* key, ProxyProfile& profile, const char* param) {
  if (!from.contains(key)) return;
  const auto& value = from.at(key);
  if (value.is_string()) profile.params[param] = value.get<std::string>();
  else if (value.is_number() || value.is_boolean()) profile.params[param] = value.dump();
  else throw std::invalid_argument("Invalid stream setting");
}

void ReadStream(const json& outbound, ProxyProfile& p) {
  const auto stream = outbound.value("streamSettings", json::object());
  if (!stream.is_object()) throw std::invalid_argument("Invalid stream settings");
  CopyParam(stream, "network", p, "type");
  CopyParam(stream, "security", p, "security");
  const auto security = p.params.contains("security") ? p.params.at("security") : "";
  if (security == "tls" || security == "reality") {
    const auto tls = stream.value(security + "Settings", json::object());
    CopyParam(tls, "serverName", p, "sni");
    CopyParam(tls, "fingerprint", p, "fp");
    if (security == "reality") {
      CopyParam(tls, "publicKey", p, "pbk");
      CopyParam(tls, "password", p, "pbk");
    }
    CopyParam(tls, "shortId", p, "sid");
    CopyParam(tls, "spiderX", p, "spx");
    CopyParam(tls, "allowInsecure", p, "allowInsecure");
    if (tls.contains("alpn")) {
      std::string joined;
      for (const auto& entry : tls.at("alpn").get<std::vector<std::string>>()) {
        if (!joined.empty()) joined += ',';
        joined += entry;
      }
      p.params["alpn"] = std::move(joined);
    }
  }
  const auto type = p.params.contains("type") ? p.params.at("type") : "";
  if (type == "ws" || type == "xhttp" || type == "httpupgrade" || type == "splithttp") {
    const char* key = type == "httpupgrade" ? "httpupgradeSettings" :
                      type == "ws" ? "wsSettings" : "xhttpSettings";
    const auto settings = stream.value(key, stream.value(type + "Settings", json::object()));
    const auto headers = settings.value("headers", json::object());
    if (!headers.is_object()) throw std::invalid_argument("Invalid transport headers");
    for (auto it = headers.begin(); it != headers.end(); ++it)
      if (IEquals(it.key(), "Host")) CopyParam(headers, it.key().c_str(), p, "host");
    CopyParam(settings, "host", p, "host");
    CopyParam(settings, "path", p, "path");
    CopyParam(settings, "mode", p, "mode");
  } else if (type == "grpc") {
    const auto settings = stream.value("grpcSettings", json::object());
    CopyParam(settings, "serviceName", p, "serviceName");
    CopyParam(settings, "authority", p, "authority");
    CopyParam(settings, "multiMode", p, "multiMode");
  } else if (type == "raw" || type == "tcp") {
    const auto settings = stream.value("rawSettings", stream.value("tcpSettings", json::object()));
    CopyParam(settings.value("header", json::object()), "type", p, "headerType");
  }
}

int ReadPort(const json& value) {
  if (!value.is_number_integer() || value < 1 || value > 65535)
    throw std::invalid_argument("Invalid port");
  return value.get<int>();
}

void AddOutbound(const json& outbound, std::vector<ProxyProfile>& result) {
  if (!outbound.is_object()) throw std::invalid_argument("Invalid outbound");
  const auto protocol = ParseProtocol(outbound.at("protocol").get<std::string>());
  if (!protocol) return;
  ProxyProfile base;
  base.protocol = *protocol;
  base.name = outbound.value("tag", "");
  base.source = "json";
  ReadStream(outbound, base);
  const bool vless = *protocol == Protocol::Vless;
  const auto& servers = outbound.at("settings").at(vless ? "vnext" : "servers");
  if (!servers.is_array() || servers.empty()) throw std::invalid_argument("Missing servers");
  for (const auto& server : servers) {
    auto p = base;
    p.address = server.at("address").get<std::string>();
    p.port = ReadPort(server.at("port"));
    if (p.name.empty()) p.name = p.address;
    const auto add = [&](ProxyProfile item) {
      if (!detail::ValidateEndpoint(item, nullptr)) throw std::invalid_argument("Invalid profile");
      item.id = detail::NewId();
      if (item.id.empty()) throw std::runtime_error("ID generation failed");
      result.push_back(std::move(item));
    };
    if (*protocol == Protocol::Shadowsocks) {
      p.user = server.at("method").get<std::string>();
      p.secret = server.at("password").get<std::string>();
      add(std::move(p));
      continue;
    }
    const auto users = server.value("users", json::array());
    if (!users.is_array() || (vless && users.empty())) throw std::invalid_argument("Invalid users");
    if (users.empty()) add(p);
    for (const auto& entry : users) {
      auto item = p;
      if (vless) {
        item.user = entry.at("id").get<std::string>();
        CopyParam(entry, "flow", item, "flow");
        CopyParam(entry, "encryption", item, "encryption");
      } else {
        item.user = entry.at("user").get<std::string>();
        item.secret = entry.value("pass", "");
      }
      add(std::move(item));
    }
  }
}

bool DecodeStored(std::string& value) {
  if (!secrets::IsProtected(value)) return true;
  auto clear = secrets::Unprotect(value);
  if (!clear) return false;
  value = std::move(*clear);
  return true;
}
}

std::optional<ProxyProfile> ParseProxyUri(std::string_view uri, std::string* error) {
  if (error) error->clear();
  const auto fail = [&](std::string_view why) -> std::optional<ProxyProfile> {
    detail::Fail(error, why);
    return {};
  };
  const auto trimmed = Trim(uri);
  uri = trimmed;
  const auto separator = uri.find("://");
  const auto scheme = ToLower(std::string(uri.substr(0, separator)));
  if (separator == uri.npos || !UriScheme(scheme)) return fail("Unsupported proxy URI scheme");
  ProxyProfile p;
  p.protocol = *ParseProtocol(scheme);
  p.source = "uri";
  uri.remove_prefix(separator + 3);
  const auto hash = uri.find('#');
  if (hash != uri.npos) {
    p.name = UrlDecode(uri.substr(hash + 1));
    uri = uri.substr(0, hash);
  }
  const auto query = uri.find('?');
  if (query != uri.npos) {
    ReadParams(uri.substr(query + 1), p);
    uri = uri.substr(0, query);
  }
  if (EndsWith(uri, "/")) uri.remove_suffix(1);
  if (scheme == "https") p.params["security"] = "tls";
  std::optional<std::string> legacy;
  if (p.protocol == Protocol::Shadowsocks && uri.find('@') == uri.npos) {
    legacy = Base64Decode(UrlDecode(uri));
    if (!legacy) return fail("Invalid legacy Shadowsocks credentials");
    uri = *legacy;
  }
  const auto at = uri.rfind('@');
  if (at != uri.npos) {
    if (!ReadCredentials(uri.substr(0, at), p, legacy.has_value()))
      return fail(p.protocol == Protocol::Vless ? "Invalid VLESS UUID" : "Invalid proxy credentials");
    uri.remove_prefix(at + 1);
  }
  const auto endpoint = detail::ParseEndpoint(uri);
  if (!endpoint) return fail("Invalid host or missing/invalid port");
  p.address = endpoint->host;
  p.port = endpoint->port;
  if (!detail::ValidateEndpoint(p, error)) return {};
  if (p.name.empty()) p.name = p.address;
  p.id = detail::NewId();
  if (p.id.empty()) return fail("Could not generate a profile ID");
  return p;
}

std::string ToUri(const ProxyProfile& p) {
  if (!detail::ValidateEndpoint(p, nullptr)) return {};
  auto scheme = detail::ProtocolName(p.protocol);
  if (scheme.empty()) return {};
  if (p.protocol == Protocol::Shadowsocks) scheme = "ss";
  if (p.protocol == Protocol::Socks5) scheme = "socks5";
  if (p.protocol == Protocol::Http && p.params.contains("security") &&
      p.params.at("security") == "tls") scheme = "https";
  std::string uri(scheme);
  uri += "://";
  if (!p.user.empty()) {
    uri += UrlEncode(p.user);
    if (p.protocol != Protocol::Vless) uri += ':' + UrlEncode(p.secret);
    uri += '@';
  }
  uri += p.address.find(':') == p.address.npos ? p.address : '[' + p.address + ']';
  uri += ':' + std::to_string(p.port);
  char separator = '?';
  for (const auto& [key, value] : p.params) {
    uri += separator + UrlEncode(key) + '=' + UrlEncode(value);
    separator = '&';
  }
  if (!p.name.empty()) uri += '#' + UrlEncode(p.name);
  return uri;
}

Subscription ParseSubscription(std::string_view body, std::string_view source_url) {
  std::string text(body);
  if (StartsWith(text, "\xef\xbb\xbf")) text.erase(0, 3);
  if (text.find("://") == text.npos) {
    const auto decoded = Base64Decode(text);
    if (decoded && decoded->find("://") != decoded->npos) text = *decoded;
  }
  if (StartsWith(text, "\xef\xbb\xbf")) text.erase(0, 3);
  Subscription result;
  size_t line_number = 0;
  for (const auto& raw : Split(text, '\n', true)) {
    ++line_number;
    const auto line = Trim(raw);
    if (line.empty() || StartsWith(line, "#")) continue;
    const auto delimiter = line.find("://");
    if (delimiter != line.npos && !UriScheme(ToLower(line.substr(0, delimiter)))) {
      ++result.skipped;
      continue;
    }
    std::string error;
    auto profile = ParseProxyUri(line, &error);
    if (profile) {
      profile->source = "subscription:" + std::string(source_url);
      result.profiles.push_back(std::move(*profile));
    } else {
      result.errors.push_back("Line " + std::to_string(line_number) + ": " + error);
    }
  }
  return result;
}

std::vector<ProxyProfile> ParseXrayJson(std::string_view text, std::string* error) {
  if (error) error->clear();
  try {
    const auto root = json::parse(text);
    std::vector<ProxyProfile> result;
    if (root.contains("outbounds")) {
      const auto& outbounds = root.at("outbounds");
      if (!outbounds.is_array()) throw std::invalid_argument("Invalid outbounds");
      for (const auto& outbound : outbounds) AddOutbound(outbound, result);
    } else {
      AddOutbound(root, result);
    }
    return result;
  } catch (...) {
    detail::Fail(error, "Invalid Xray JSON or supported outbound settings");
    return {};
  }
}

json ToJson(const ProxyProfile& p, bool protect_secrets) {
  auto user = p.user;
  auto secret = p.secret;
  if (protect_secrets) {
    if (!secret.empty()) {
      auto blob = secrets::Protect(secret);
      if (!blob) return nullptr;
      secret = std::move(*blob);
    }
    if (p.protocol == Protocol::Vless) {
      auto blob = secrets::Protect(user);
      if (!blob) return nullptr;
      user = std::move(*blob);
    }
  }
  return {{"id", p.id}, {"name", p.name}, {"protocol", detail::ProtocolName(p.protocol)},
          {"address", p.address}, {"port", p.port}, {"user", user}, {"secret", secret},
          {"params", p.params}, {"source", p.source}};
}

std::optional<ProxyProfile> FromJson(const json& j, std::string* error) {
  if (error) error->clear();
  try {
    const auto protocol = ParseProtocol(j.at("protocol").get<std::string>());
    if (!protocol) throw std::invalid_argument("Unknown protocol");
    ProxyProfile result{j.value("id", ""), j.value("name", ""), *protocol,
                        j.at("address").get<std::string>(), ReadPort(j.at("port")),
                        j.value("user", ""), j.value("secret", ""),
                        j.value("params", std::map<std::string, std::string>{}),
                        j.value("source", "manual")};
    if (!DecodeStored(result.secret) ||
        (*protocol == Protocol::Vless && !DecodeStored(result.user))) {
      detail::Fail(error, "Could not unprotect proxy credentials");
      return {};
    }
    if (!detail::ValidateEndpoint(result, error)) return {};
    if (result.id.empty()) {
      result.id = detail::NewId();
      if (result.id.empty()) {
        detail::Fail(error, "Could not generate a profile ID");
        return {};
      }
    }
    return result;
  } catch (...) {
    detail::Fail(error, "Invalid stored proxy profile");
    return {};
  }
}

std::string Redacted(const ProxyProfile& p) {
  std::string result(detail::ProtocolName(p.protocol));
  if (detail::Hostname(p.address)) result += " " + p.address;
  else if (detail::IpLiteral(p.address, true)) result += " [" + p.address + ']';
  return result + ':' + std::to_string(p.port);
}
}
