#include "net/xray_config.h"
#include "net/detail.h"
#include "net/profile_detail.h"

#include <algorithm>
#include <initializer_list>

namespace rb::net {
using nlohmann::json;
namespace {
std::string Param(const ProxyProfile& p, const char* key, std::string_view fallback = {}) {
  auto it = p.params.find(key);
  return it == p.params.end() ? std::string(fallback) : it->second;
}

bool OneOf(std::string_view value, std::initializer_list<std::string_view> choices) {
  return std::find(choices.begin(), choices.end(), value) != choices.end();
}

void Copy(const ProxyProfile& p, json& to, const char* key, const char* dest) {
  auto it = p.params.find(key);
  if (it != p.params.end()) to[dest] = it->second;
}

bool Enabled(const ProxyProfile& p, const char* key) {
  return OneOf(Param(p, key), {"true", "1"});
}

json Stream(const ProxyProfile& p) {
  auto network = Param(p, "type", "tcp");
  if (network == "splithttp") network = "xhttp";
  const auto security = Param(p, "security", "none");
  json stream = {{"network", network}, {"security", security}};
  if (security != "none") {
    json settings = json::object();
    Copy(p, settings, "sni", "serverName");
    Copy(p, settings, "fp", "fingerprint");
    if (p.params.contains("alpn")) settings["alpn"] = Split(Param(p, "alpn"), ',');
    if (security == "reality") {
      // Recent Xray calls this field password. Older versions read publicKey.
      Copy(p, settings, "pbk", "password");
      Copy(p, settings, "pbk", "publicKey");
      Copy(p, settings, "sid", "shortId");
      Copy(p, settings, "spx", "spiderX");
    } else if (p.params.contains("allowInsecure")) {
      settings["allowInsecure"] = Enabled(p, "allowInsecure");
    }
    stream[security + "Settings"] = std::move(settings);
  }
  json transport = json::object();
  if (network == "ws" || network == "xhttp" || network == "httpupgrade") {
    Copy(p, transport, "path", "path");
    Copy(p, transport, "host", "host");
    if (network == "xhttp") Copy(p, transport, "mode", "mode");
  } else if (network == "grpc") {
    Copy(p, transport, "serviceName", "serviceName");
    Copy(p, transport, "authority", "authority");
    if (p.params.contains("multiMode")) transport["multiMode"] = Enabled(p, "multiMode");
    else if (p.params.contains("mode")) transport["multiMode"] = Param(p, "mode") == "multi";
  } else if (p.params.contains("headerType")) {
    transport["header"] = {{"type", Param(p, "headerType")}};
  }
  if (!transport.empty()) stream[network + "Settings"] = std::move(transport);
  return stream;
}

json Outbound(const ProxyProfile& p) {
  json server = {{"address", p.address}, {"port", p.port}};
  const char* list = "servers";
  if (p.protocol == Protocol::Vless) {
    list = "vnext";
    json user = {{"id", p.user}, {"encryption", Param(p, "encryption", "none")}};
    Copy(p, user, "flow", "flow");
    server["users"] = json::array({user});
  } else if (p.protocol == Protocol::Shadowsocks) {
    server["method"] = p.user;
    server["password"] = p.secret;
  } else if (!p.user.empty()) {
    server["users"] = json::array({{{"user", p.user}, {"pass", p.secret}}});
  }
  return {{"tag", "proxy"}, {"protocol", detail::ProtocolName(p.protocol)},
          {"settings", {{list, json::array({server})}}}, {"streamSettings", Stream(p)}};
}

json Inbound(const char* protocol, int port) {
  json inbound = {{"listen", "127.0.0.1"}, {"port", port}, {"protocol", protocol},
                  {"tag", protocol}, {"sniffing", {{"enabled", true}, {"routeOnly", true},
                   {"destOverride", {"http", "tls", "quic"}}}}};
  if (std::string_view(protocol) == "socks") inbound["settings"] = {{"auth", "noauth"}, {"udp", true}};
  return inbound;
}
}

bool ValidateForXray(const ProxyProfile& p, std::string* error) {
  if (error) error->clear();
  if (!detail::ValidateEndpoint(p, error)) return false;
  if (detail::ProtocolName(p.protocol).empty()) return detail::Fail(error, "Unsupported protocol");
  const auto type = Param(p, "type", "tcp");
  const auto security = Param(p, "security", "none");
  if (!OneOf(type, {"tcp", "raw", "ws", "grpc", "xhttp", "httpupgrade", "splithttp"}))
    return detail::Fail(error, "Unsupported transport");
  if (!OneOf(security, {"none", "tls", "reality"}))
    return detail::Fail(error, "Unsupported transport security");
  if (security == "reality" && Param(p, "pbk").empty())
    return detail::Fail(error, "REALITY requires a public key");
  if (security == "reality" && !OneOf(type, {"tcp", "raw", "grpc", "xhttp", "splithttp"}))
    return detail::Fail(error, "REALITY requires TCP/raw, gRPC or XHTTP");
  const auto flow = Param(p, "flow");
  if (!flow.empty() && (flow != "xtls-rprx-vision" || p.protocol != Protocol::Vless ||
      !OneOf(type, {"tcp", "raw"}) || security == "none"))
    return detail::Fail(error, "Vision requires VLESS over TCP/raw with TLS or REALITY");
  if (p.protocol == Protocol::Shadowsocks &&
      !OneOf(p.user, {"aes-128-gcm", "aes-256-gcm", "chacha20-poly1305",
                     "chacha20-ietf-poly1305", "xchacha20-poly1305", "xchacha20-ietf-poly1305",
                     "2022-blake3-aes-128-gcm", "2022-blake3-aes-256-gcm",
                     "2022-blake3-chacha20-poly1305", "none", "plain"}))
    return detail::Fail(error, "Unsupported Shadowsocks method");
  if (!Param(p, "plugin").empty()) return detail::Fail(error, "Unsupported proxy plugin");
  return true;
}

std::string BuildXrayConfig(const ProxyProfile& profile, const XrayOptions& options) {
  if (!ValidateForXray(profile) || options.socks_port < 1 || options.socks_port > 65535 ||
      options.http_port < 1 || options.http_port > 65535 ||
      options.socks_port == options.http_port ||
      !OneOf(options.log_level, {"debug", "info", "warning", "error", "none"})) return {};
  try {
    const json config = {
        {"log", {{"loglevel", options.log_level}}},
        {"inbounds", json::array({Inbound("socks", options.socks_port), Inbound("http", options.http_port)})},
        {"outbounds", json::array({Outbound(profile), {{"tag", "block"}, {"protocol", "blackhole"}}})},
        {"routing", {{"domainStrategy", "AsIs"}, {"rules", json::array({
           {{"type", "field"}, {"inboundTag", {"socks", "http"}}, {"outboundTag", "proxy"}}})}}}};
    return config.dump();
  } catch (...) {
    return {};
  }
}
}
