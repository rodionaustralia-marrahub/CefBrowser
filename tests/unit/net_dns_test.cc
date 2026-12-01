#include "test.h"
#include "net/dns.h"

#include <random>

using namespace rb::net;
namespace {
void Bytes(std::string& out, std::initializer_list<unsigned char> bytes) {
  for (auto byte : bytes) out += static_cast<char>(byte);
}

std::string Response() {
  auto packet = BuildQuery("example.test", 1, 0x1234);
  if (packet.size() < 12) return {};
  packet[2] = static_cast<char>(0x81);
  packet[3] = static_cast<char>(0x80);
  packet[7] = 3;
  // CNAME to "test", an A at the original question name and an AAAA at the same name.
  Bytes(packet, {0xc0, 0x0c, 0, 5, 0, 1, 0, 0, 0, 20, 0, 2, 0xc0, 0x14});
  Bytes(packet, {0xc0, 0x0c, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 192, 0, 2, 17});
  Bytes(packet, {0xc0, 0x0c, 0, 28, 0, 1, 0, 0, 0, 30, 0, 16,
                 0x20, 1, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2});
  return packet;
}
}

TEST(net_dns_templates_and_providers) {
  for (const auto url : {"https://dns.example/dns-query", "https://dns.example:8443/query{?dns}",
                         "HTTPS://[2001:db8::1]/?key=example"}) CHECK(ValidateDohTemplate(url));
  for (const auto url : {"http://192.0.2.1/query", "http://dns.example/query",
      "https://u:p@dns.example/query", "https://@dns.example", "https:///query", "https://",
      "https://dns.example#fragment", "https://dns.example/{?dns}/a", "https://dns.example:0/"}) {
    std::string error;
    CHECK(!ValidateDohTemplate(url, &error) && !error.empty());
  }
  CHECK(ValidateDotHost("dns.example."));
  CHECK(!ValidateDotHost("https://dns.example"));
  CHECK(!ValidateDotHost("dns.example:853"));
  CHECK(!ValidateDotHost("dns..example"));
  std::string error;
  const auto providers = LoadProviders(R"({"providers":[
      {"id":"some","name":"Some","doh_template":"https://dns.example/{id}{?dns}",
       "dot_host":"dns.example","bootstrap_ips":["192.0.2.12","2001:db8::12"],"needs_config_id":true},
      {"id":"dot","name":"DoT","dot_host":"dot.example"}]})", &error);
  CHECK(error.empty());
  CHECK_EQ(providers.size(), 2u);
  if (!providers.empty()) {
    CHECK_EQ(ApplyConfigId(providers[0], "ab/12#"), "https://dns.example/ab%2F12%23{?dns}");
    CHECK(ApplyConfigId(providers[0], "").empty());
  }
  CHECK(LoadProviders(R"([{"id":"x","name":"x","dot_host":"dot.example","bootstrap_ips":["bad"]}])",
                      &error).empty());
  CHECK(!error.empty());
}

TEST(net_dns_wire_query_and_compressed_answers) {
  const auto query = BuildQuery("example.test.", 28, 0x1234);
  std::string expected;
  Bytes(expected, {0x12, 0x34, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0});
  expected += "\x07" "example" "\x04" "test";
  Bytes(expected, {0, 0, 28, 0, 1});
  CHECK(query == expected);
  CHECK(BuildQuery("invalid..name", 1, 0).empty());
  CHECK(BuildQuery(std::string(64, 'a') + ".test", 1, 0).empty());
  CHECK(BuildQuery("bad label", 1, 0).empty());
  CHECK(BuildQuery("", 1, 0).empty());
  CHECK(!BuildQuery(".", 1, 0).empty());
  const auto response = ParseResponse(Response());
  CHECK(response.ok);
  CHECK_EQ(response.rcode, 0);
  CHECK_EQ(response.min_ttl, 30u);
  CHECK((response.addresses == std::vector<std::string>{"192.0.2.17", "2001:db8::2"}));
  auto no_domain = BuildQuery("domain.test", 1, 0);
  no_domain[2] = static_cast<char>(0x81);
  no_domain[3] = static_cast<char>(0x83);
  auto negative = ParseResponse(no_domain);
  CHECK(!negative.ok);
  CHECK_EQ(negative.rcode, 3);
  CHECK(negative.addresses.empty());
}

TEST(net_dns_wire_truncation_and_garbage) {
  const auto response = Response();
  CHECK(!response.empty());
  for (size_t i = 0; i < response.size(); ++i) CHECK(!ParseResponse(std::string_view(response).substr(0, i)).ok);
  CHECK(!ParseResponse(response + "tail").ok);
  auto self_reference = response;
  if (self_reference.size() > 13) {
    self_reference[12] = static_cast<char>(0xc0);
    self_reference[13] = 12;
    CHECK(!ParseResponse(self_reference).ok);
  }
  std::mt19937 rng(0xd501);
  for (size_t run = 0; run < 2500; ++run) {
    std::string bytes(rng() % 512, '\0');
    for (auto& byte : bytes) byte = static_cast<char>(rng() & 0xff);
    if (bytes.size() > 3) {
      bytes[2] = static_cast<char>(0x81);
      bytes[3] = static_cast<char>(0x80);
    }
    const auto parsed = ParseResponse(bytes);
    CHECK(!parsed.ok);
  }
}

TEST(net_dns_ranking_by_reachability_and_stability) {
  const auto ranked = Rank({{"never", false, 0}, {"flaky", true, 10}, {"stable", true, 101},
                            {"fast", true, 25}, {"flaky", false, 0}, {"stable", true, 97}});
  CHECK_EQ(ranked.size(), 4u);
  if (ranked.size() != 4) return;
  CHECK_EQ(ranked[0].provider_id, "fast");
  CHECK_EQ(ranked[1].provider_id, "stable");
  CHECK_EQ(ranked[1].ewma_ms, 100.0);
  CHECK_EQ(ranked[2].provider_id, "flaky");
  CHECK_EQ(ranked[2].success_rate, 0.75);
  CHECK(!ranked[2].reachable);
  CHECK(!ranked[3].reachable && ranked[3].provider_id == "never");
  CHECK(Rank({}).empty());
  const auto recovered = Rank({{"recovered", true, 100}, {"recovered", false, 0},
                               {"recovered", true, 200}});
  CHECK(recovered.size() == 1 && recovered[0].reachable && recovered[0].ewma_ms == 125);
}
