#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rb::net {
struct DnsProvider {
  std::string id, name, doh_template, dot_host;
  std::vector<std::string> bootstrap_ips;
  bool needs_config_id = false;
  std::string notes;
};

// Accepts an array or an object with a providers array.
std::vector<DnsProvider> LoadProviders(std::string_view json_text, std::string* error = nullptr);
// Percent-encodes a configuration ID. Returns empty if a required ID is missing.
std::string ApplyConfigId(const DnsProvider& provider, std::string_view id);
bool ValidateDohTemplate(std::string_view url, std::string* error = nullptr);
bool ValidateDotHost(std::string_view host, std::string* error = nullptr);

// BuildQuery returns empty for an invalid DNS name or zero question type.
std::string BuildQuery(std::string_view name, uint16_t qtype, uint16_t id);
struct DnsResponse {
  bool ok = false;  // Complete, well-formed response with RCODE 0.
  int rcode = -1;
  std::vector<std::string> addresses;
  uint32_t min_ttl = 0;
};
DnsResponse ParseResponse(std::string_view bytes);

struct DohProbeResult {
  bool ok = false;
  int http_status = 0, rcode = -1;
  double ms = 0;
  std::vector<std::string> addresses;
  std::string error;
};
// Probes with an A question using an explicit HTTP proxy or explicit direct access.
DohProbeResult ProbeDoh(std::string_view doh_template, std::string_view name,
                        int timeout_ms, std::string_view proxy = {});

struct ProbeSample {
  std::string provider_id;
  bool ok = false;
  double ms = 0;
};
struct RankedProvider {
  std::string provider_id;
  bool reachable = false;
  double ewma_ms = 0, success_rate = 0, adjusted_ms = 0;
};
// Samples are chronological. Reachability comes from the latest sample.
std::vector<RankedProvider> Rank(const std::vector<ProbeSample>& samples);
}
