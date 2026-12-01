#include "test.h"
#include "common/util.h"
#include "net/proxy_profile.h"
#include "net/secrets.h"
#include "net/xray_config.h"

using namespace rb::net;
using nlohmann::json;

namespace {
constexpr std::string_view kUuid = "00112233-4455-6677-8899-aabbccddeeff";
std::string Vless(std::string_view suffix = {}) {
  return "vless://" + std::string(kUuid) + "@relay.example:443" + std::string(suffix);
}
std::string UrlSafe(std::string raw) {
  for (auto& c : raw) {
    if (c == '+') c = '-';
    if (c == '/') c = '_';
  }
  while (!raw.empty() && raw.back() == '=') raw.pop_back();
  return raw;
}
}

TEST(net_dpapi_roundtrip_and_tamper) {
  const std::string binary("fake\0credential\xff", 16);
  auto encrypted = secrets::Protect(binary);
  CHECK(encrypted && secrets::IsProtected(*encrypted));
  if (!encrypted) return;
  CHECK(*encrypted != binary);
  CHECK(secrets::Unprotect(*encrypted) == binary);
  const auto empty = secrets::Protect("");
  CHECK(empty && secrets::Unprotect(*empty) == "");
  CHECK(!secrets::Unprotect("plaintext"));
  auto bytes = rb::Base64Decode(std::string_view(*encrypted).substr(9));
  CHECK(bytes && !bytes->empty());
  if (!bytes || bytes->empty()) return;
  bytes->back() ^= 1;
  CHECK(!secrets::Unprotect("dpapi:v1:" + rb::Base64Encode(*bytes)));
  CHECK(!secrets::Unprotect(*encrypted + "="));
}

TEST(net_proxy_uri_forms_and_roundtrip) {
  const auto credentials = UrlSafe(rb::Base64Encode("aes-256-gcm:pass@word:#%"));
  const auto legacy = rb::Base64Encode("aes-256-gcm:pass%literal@[2001:db8::abcd]:8388");
  const std::vector<std::string> uris = {
      Vless("?type=ws&security=tls&path=%2Fsome%3Fx%3D1&sni=relay.example#Name%20%F0%9F%8C%8F"),
      "ss://" + credentials + "@[2001:db8::1]:1234/?plugin=test%3Bflag#SS%2B",
      "ss://aes-256-gcm:p%40ss%3Aword@relay.example:8388#plain",
      "ss://" + legacy + "#old",
      "socks://user:pass@relay.example:1080",
      "socks5://" + rb::Base64Encode("user:pass") + "@[::1]:1080",
      "socks5://relay.example:1080",
      "http://name:p%40ss@relay.example:80#plain",
      "https://relay.example:443?security=none#tls"};
  for (const auto& uri : uris) {
    std::string error;
    auto first = ParseProxyUri(uri, &error);
    CHECK(first && error.empty());
    if (!first) continue;
    auto second = ParseProxyUri(ToUri(*first), &error);
    CHECK(second && error.empty());
    if (!second) continue;
    CHECK(first->protocol == second->protocol);
    CHECK_EQ(first->name, second->name);
    CHECK_EQ(first->address, second->address);
    CHECK_EQ(first->port, second->port);
    CHECK_EQ(first->user, second->user);
    CHECK_EQ(first->secret, second->secret);
    CHECK(first->params == second->params);
  }
  CHECK(ParseProxyUri(uris[0])->params.at("path") == "/some?x=1");
  CHECK(ParseProxyUri(uris[0])->name == "Name 🌏");
  CHECK(ParseProxyUri(uris[1])->secret == "pass@word:#%");
  CHECK(ParseProxyUri(uris[3])->secret == "pass%literal");
  CHECK(ParseProxyUri(uris[5])->user == "user");
  CHECK(ParseProxyUri(uris[8])->params.at("security") == "tls");
}

TEST(net_proxy_uri_rejects_invalid_values) {
  for (std::string_view uri : {"vmess://anything", "http://example.org", "http://host:0",
       "http://host:65536", "http://host:42oops", "http://host:-3", "http://host:+3",
       "http://host:", "http://:80", "http://[not-an-ip]:80", "http://[::1]extra:80",
       "http://::1:80", "http://host\\name:80", "http://host:80/another",
       "vless://xyz@example.org:443", "vless://example.org:443", "ss://notbase64",
       "ss://aes-256-gcm:@host:231", "http://:pass@host:80"}) {
    std::string error;
    CHECK(!ParseProxyUri(uri, &error));
    CHECK(!error.empty());
  }
}

TEST(net_proxy_subscription_formats) {
  const auto payload = "\xef\xbb\xbf" + Vless() +
      "\r\nvmess://unsupported\nhysteria2://unsupported\nhttp://broken\nss://aes-128-gcm:fake@ss.example:4\n";
  const auto encoded = UrlSafe(rb::Base64Encode(payload));
  auto wrapped = encoded.substr(0, 28) + "\r\n" + encoded.substr(28);
  for (const auto& input : {payload, rb::Base64Encode(payload), encoded, wrapped}) {
    auto result = ParseSubscription(input, "https://feed.example/sub");
    CHECK_EQ(result.profiles.size(), 2u);
    CHECK_EQ(result.skipped, 2);
    CHECK_EQ(result.errors.size(), 1u);
    if (!result.profiles.empty())
      CHECK_EQ(result.profiles[0].source, "subscription:https://feed.example/sub");
  }
  CHECK_EQ(ParseSubscription("trojan://skip", "").skipped, 1);
  CHECK(ParseSubscription("#comment\n  \n", "").errors.empty());
}

TEST(net_proxy_xray_json_import) {
  std::string error;
  const auto vless = R"({"protocol":"vless","tag":"remote","settings":{"vnext":[{
    "address":"remote.example", "port":443, "users":[{"id":"00112233-4455-6677-8899-aabbccddeeff",
      "encryption":"none"},{"id":"00112233-4455-6677-8899-aabbccddeeee"}]}]},
    "streamSettings":{"network":"grpc","security":"reality","grpcSettings":{"serviceName":"service"},
    "realitySettings":{"serverName":"sni.example","fingerprint":"chrome","publicKey":"fixture",
    "shortId":"12","spiderX":"/", "alpn":["h2","http/1.1"]}}})";
  auto outbounds = json::array({json::parse(vless), {{"protocol", "freedom"}},
      {{"protocol", "blackhole"}}, {{"protocol", "dns"}},
      json::parse(R"({"protocol":"shadowsocks","settings":{"servers":[{"address":"ss.example","port":12,
        "method":"aes-128-gcm","password":"dummy-ss"}]}})"),
      json::parse(R"({"protocol":"socks","settings":{"servers":[{"address":"socks.example","port":1080,
        "users":[{"user":"dummy","pass":"dummy-socks"}]}]}})"),
      json::parse(R"({"protocol":"http","settings":{"servers":[{"address":"http.example","port":123}]},
        "streamSettings":{"network":"ws","security":"tls","wsSettings":{"path":"/abc","headers":{"Host":"ws.example"}}}})")});
  auto profiles = ParseXrayJson(json{{"outbounds", outbounds}}.dump(), &error);
  CHECK(error.empty());
  CHECK_EQ(profiles.size(), 5u);
  if (profiles.size() == 5) {
    CHECK_EQ(profiles[0].source, "json");
    CHECK_EQ(profiles[0].params.at("serviceName"), "service");
    CHECK_EQ(profiles[0].params.at("alpn"), "h2,http/1.1");
    CHECK_EQ(profiles[0].params.at("pbk"), "fixture");
    CHECK_EQ(profiles[0].params.at("sid"), "12");
    CHECK_EQ(profiles[2].secret, "dummy-ss");
    CHECK_EQ(profiles[3].secret, "dummy-socks");
    CHECK_EQ(profiles[4].params.at("host"), "ws.example");
    CHECK_EQ(profiles[4].params.at("path"), "/abc");
  }
  CHECK_EQ(ParseXrayJson(vless).size(), 2u);
  CHECK(ParseXrayJson("{\"outbounds\":{}}", &error).empty() && !error.empty());
}

TEST(net_proxy_storage_and_safe_logs) {
  auto profile = ParseProxyUri(Vless("?security=reality&pbk=FAKE_PUBLIC_KEY&sid=efdead#label"));
  CHECK(profile);
  if (!profile) return;
  profile->secret = "fixture-only-secret-string";
  profile->name = "Do not log this\n";
  const auto stored = ToJson(*profile, true);
  CHECK(stored.is_object());
  if (!stored.is_object()) return;
  CHECK(stored.dump().find(kUuid) == std::string::npos);
  CHECK(stored.dump().find(profile->secret) == std::string::npos);
  CHECK(secrets::IsProtected(stored.at("user").get<std::string>()));
  CHECK(secrets::IsProtected(stored.at("secret").get<std::string>()));
  const auto result = FromJson(stored);
  CHECK(result && result->user == kUuid && result->secret == profile->secret);
  CHECK(FromJson(ToJson(*profile, false))->user == kUuid);
  auto corrupt = stored;
  corrupt["user"] = "dpapi:v1:bad";
  CHECK(!FromJson(corrupt));
  const auto log = Redacted(*profile);
  CHECK(log.find_first_of("\r\n") == log.npos);
  for (const auto& hidden : {profile->user, profile->secret, profile->params.at("pbk"), profile->params.at("sid")})
    CHECK(log.find(hidden) == log.npos);
}

TEST(net_xray_config_and_validation) {
  const std::vector<std::pair<std::string_view, const char*>> transports = {
    {"?type=tcp&security=tls&headerType=none&sni=sni.example", "tcp"},
    {"?type=raw&security=reality&pbk=test&sid=ff&flow=xtls-rprx-vision", "raw"},
    {"?type=ws&security=tls&path=%2Fx&host=ws.example", "ws"},
    {"?type=grpc&security=tls&serviceName=svc&mode=multi", "grpc"},
    {"?type=grpc&security=reality&pbk=test&serviceName=svc", "grpc"},
    {"?type=xhttp&security=tls&mode=auto&path=%2Fx", "xhttp"},
    {"?type=httpupgrade&security=tls&path=%2Fx&host=ws.example", "httpupgrade"}};
  const auto verify = [](const ProxyProfile& profile) {
    std::string error;
    CHECK(ValidateForXray(profile, &error) && error.empty());
    const auto config = json::parse(BuildXrayConfig(profile, {10801, 10802}), nullptr, false);
    CHECK(config.is_object());
    if (!config.is_object()) return json::object();
    CHECK_EQ(config.at("inbounds").size(), 2u);
    for (const auto& in : config.at("inbounds")) {
      CHECK(in.at("listen") == "127.0.0.1");
      CHECK(in.at("sniffing").at("routeOnly") == true);
      CHECK(in.at("sniffing").at("destOverride") == json({"http", "tls", "quic"}));
    }
    CHECK(config.at("inbounds").at(0).at("settings").at("udp") == true);
    CHECK_EQ(config.at("outbounds").size(), 2u);
    for (const auto& out : config.at("outbounds")) CHECK(out.at("protocol") != "freedom");
    CHECK(config.at("outbounds").at(1).at("protocol") == "blackhole");
    CHECK(config.at("routing").at("domainStrategy") == "AsIs");
    CHECK(config.at("routing").at("rules").at(0).at("outboundTag") == "proxy");
    CHECK(!config.contains("dns"));
    return config.at("outbounds").at(0);
  };
  for (const auto& [suffix, name] : transports) {
    const auto profile = ParseProxyUri(Vless(suffix));
    CHECK(profile);
    if (!profile) continue;
    const auto outbound = verify(*profile);
    if (outbound.empty()) continue;
    CHECK(outbound.at("streamSettings").at("network") == name);
    const auto& stream = outbound.at("streamSettings");
    if (stream.at("security") == "reality")
      CHECK(stream.at("realitySettings").at("password") == "test");
    if (stream.at("network") == "grpc" && stream.at("security") == "tls")
      CHECK(stream.at("grpcSettings").at("multiMode") == true);
    const auto imported = ParseXrayJson(outbound.dump());
    CHECK_EQ(imported.size(), 1u);
    if (!imported.empty()) CHECK(imported[0].params.at("type") == name);
  }
  for (const auto uri : {"ss://aes-256-gcm:test@host:443", "socks5://user:test@host:1080",
                        "http://user:test@host:80", "https://user:test@host:443"}) {
    auto profile = ParseProxyUri(uri);
    CHECK(profile);
    if (!profile) continue;
    const auto outbound = verify(*profile);
    if (!outbound.empty()) CHECK(outbound.dump().find("test") != std::string::npos);
  }
  for (const auto suffix : {"?security=reality", "?security=tls&type=ws&flow=xtls-rprx-vision",
                            "?security=reality&type=ws&pbk=test", "?security=unsupported", "?type=kcp"}) {
    auto profile = ParseProxyUri(Vless(suffix));
    CHECK(profile && !ValidateForXray(*profile));
  }
  auto profile = ParseProxyUri("ss://unknown:test@host:22");
  CHECK(profile && !ValidateForXray(*profile));
  CHECK(BuildXrayConfig(*ParseProxyUri(Vless()), {10, 10}).empty());
}
