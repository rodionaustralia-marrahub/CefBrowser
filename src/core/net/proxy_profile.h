#pragma once
#include "json.hpp"

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rb::net {
enum class Protocol { Vless, Shadowsocks, Socks5, Http };
struct ProxyProfile {
  std::string id, name;
  Protocol protocol = Protocol::Socks5;
  std::string address;  // Unbracketed for IPv6.
  int port = 0;
  std::string user;     // VLESS UUID, SS method, or SOCKS/HTTP username.
  std::string secret;   // Plaintext in memory.
  std::map<std::string, std::string> params;
  std::string source = "manual";
};

std::optional<ProxyProfile> ParseProxyUri(std::string_view uri, std::string* error = nullptr);
// Serializes credentials. Never use this output in logs.
std::string ToUri(const ProxyProfile& profile);
struct Subscription {
  std::vector<ProxyProfile> profiles;
  int skipped = 0;
  std::vector<std::string> errors;
};
Subscription ParseSubscription(std::string_view body, std::string_view source_url);
std::vector<ProxyProfile> ParseXrayJson(std::string_view text, std::string* error = nullptr);
// Returns JSON null if protection fails. FromJson accepts legacy plaintext fields.
nlohmann::json ToJson(const ProxyProfile& profile, bool protect_secrets);
std::optional<ProxyProfile> FromJson(const nlohmann::json& json, std::string* error = nullptr);
std::string Redacted(const ProxyProfile& profile);
}
