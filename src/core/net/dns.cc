#include <winsock2.h>
#include <ws2tcpip.h>

#include "net/dns.h"
#include "net/http_detail.h"
#include "json.hpp"

#include <bcrypt.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <set>

namespace rb::net {
namespace {
constexpr std::string_view kDnsSuffix = "{?dns}";
constexpr size_t kMaxDnsMessage = 65535;
constexpr uint16_t kAddressA = 1;
constexpr uint16_t kAddressAaaa = 28;

std::string ReplaceId(std::string text, std::string_view replacement) {
  for (size_t i = 0; (i = text.find("{id}", i)) != text.npos; i += replacement.size())
    text.replace(i, 4, replacement);
  return text;
}

std::optional<detail::HttpUrl> DohUrl(std::string_view url) {
  if (EndsWith(url, kDnsSuffix)) url.remove_suffix(kDnsSuffix.size());
  if (url.find_first_of("{}") != url.npos) return {};
  auto parsed = detail::ParseHttpUrl(url);
  if (!parsed || !parsed->secure) return {};
  return parsed;
}

void Put16(std::string& bytes, uint16_t value) {
  bytes += static_cast<char>(value >> 8);
  bytes += static_cast<char>(value & 0xff);
}

uint16_t Get16(std::string_view bytes, size_t at) {
  return static_cast<uint16_t>((static_cast<unsigned char>(bytes[at]) << 8) |
                               static_cast<unsigned char>(bytes[at + 1]));
}

uint32_t Get32(std::string_view bytes, size_t at) {
  return (static_cast<uint32_t>(Get16(bytes, at)) << 16) | Get16(bytes, at + 2);
}

bool ReadName(std::string_view bytes, size_t& position) {
  size_t cursor = position, expanded = 1, hops = 0;
  bool jumped = false;
  while (cursor < bytes.size()) {
    const auto size = static_cast<unsigned char>(bytes[cursor++]);
    if ((size & 0xc0) == 0xc0) {
      if (cursor == bytes.size() || ++hops > 128) return false;
      const size_t target = ((size & 0x3f) << 8) | static_cast<unsigned char>(bytes[cursor]);
      if (target < 12 || target >= cursor - 1) return false;
      if (!jumped) position = cursor + 1;
      jumped = true;
      cursor = target;
      continue;
    }
    if (size > 63 || size > bytes.size() - cursor) return false;
    if (size == 0) {
      if (!jumped) position = cursor;
      return true;
    }
    expanded += 1 + size;
    if (expanded > 255) return false;
    cursor += size;
  }
  return false;
}

bool AppendRecord(std::string_view bytes, size_t& at, bool answer, DnsResponse& response) {
  if (!ReadName(bytes, at) || bytes.size() - at < 10) return false;
  const auto type = Get16(bytes, at);
  const auto record_class = Get16(bytes, at + 2);
  const auto ttl = Get32(bytes, at + 4);
  const auto length = Get16(bytes, at + 8);
  at += 10;
  if (length > bytes.size() - at) return false;
  const auto next = at + length;
  if (record_class == 1 && type == 5) {
    if (!ReadName(bytes, at) || at != next) return false;
  } else if (record_class == 1 && (type == kAddressA || type == kAddressAaaa)) {
    if (length != (type == kAddressA ? 4 : 16)) return false;
    if (answer) {
      char address[INET6_ADDRSTRLEN] = {};
      if (!InetNtopA(type == kAddressA ? AF_INET : AF_INET6, bytes.data() + at,
                    address, sizeof address)) return false;
      response.min_ttl = response.addresses.empty() ? ttl : (std::min)(response.min_ttl, ttl);
      response.addresses.emplace_back(address);
    }
  } else if (!answer && type == 41) {
    // EDNS carries its extended RCODE in the high TTL byte.
    response.rcode |= static_cast<int>((ttl >> 24) << 4);
  }
  at = next;
  return true;
}

DohProbeResult DoProbe(std::string_view url, std::string_view name, int timeout_ms,
                       std::string_view proxy) {
  DohProbeResult result;
  auto endpoint = DohUrl(url);
  if (!endpoint) {
    result.error = "Invalid HTTPS DoH URL";
    return result;
  }
  uint16_t id;
  if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&id), sizeof id,
                      BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
    result.error = "Could not generate a DNS query ID";
    return result;
  }
  auto body = BuildQuery(name, kAddressA, id);
  if (body.empty()) {
    result.error = "Invalid DNS name";
    return result;
  }
  detail::HttpHandles http;
  if (!http.Open(*endpoint, proxy, timeout_ms, L"POST", &result.error)) return result;
  constexpr wchar_t headers[] = L"Content-Type: application/dns-message\r\n"
                                L"Accept: application/dns-message\r\n";
  const auto length = static_cast<DWORD>(body.size());
  if (!WinHttpSendRequest(http.request, headers, static_cast<DWORD>(-1), body.data(), length, length, 0) ||
      !WinHttpReceiveResponse(http.request, nullptr)) {
    detail::WinHttpError(&result.error, "DoH request");
    return result;
  }
  if (!http.Status(result.http_status, &result.error)) return result;
  if (result.http_status != 200) {
    result.error = "DoH server returned a non-200 status";
    return result;
  }
  wchar_t content_type[128]{};
  DWORD content_size = sizeof content_type;
  if (!WinHttpQueryHeaders(http.request, WINHTTP_QUERY_CONTENT_TYPE, WINHTTP_HEADER_NAME_BY_INDEX,
                           content_type, &content_size, WINHTTP_NO_HEADER_INDEX) ||
      !IEquals(Trim(Split(WideToUtf8(content_type), ';', true).front()), "application/dns-message")) {
    result.error = "Unexpected DoH response content type";
    return result;
  }
  std::string response;
  char buffer[4096];
  for (;;) {
    DWORD read = 0;
    if (!WinHttpReadData(http.request, buffer, sizeof buffer, &read)) {
      detail::WinHttpError(&result.error, "DoH response read");
      return result;
    }
    if (!read) break;
    if (read > kMaxDnsMessage - response.size()) {
      result.error = "DNS message exceeds 65535 bytes";
      return result;
    }
    response.append(buffer, read);
  }
  if (response.size() < body.size() || Get16(response, 0) != id || Get16(response, 4) != 1 ||
      !IEquals(std::string_view(response).substr(12, body.size() - 12), std::string_view(body).substr(12))) {
    result.error = "DNS response does not match the query";
    return result;
  }
  auto parsed = ParseResponse(response);
  result.rcode = parsed.rcode;
  result.ok = parsed.ok && !parsed.addresses.empty();
  result.addresses = std::move(parsed.addresses);
  if (!result.ok) result.error = "No address in a successful DNS response";
  return result;
}
}

std::vector<DnsProvider> LoadProviders(std::string_view text, std::string* error) {
  if (error) error->clear();
  try {
    const auto root = nlohmann::json::parse(text);
    const auto& items = root.is_object() ? root.at("providers") : root;
    if (!items.is_array()) throw std::invalid_argument("Expected provider array");
    std::vector<DnsProvider> providers;
    std::set<std::string> ids;
    for (const auto& j : items) {
      DnsProvider p{j.at("id").get<std::string>(), j.at("name").get<std::string>(),
                    j.value("doh_template", ""), j.value("dot_host", ""),
                    j.value("bootstrap_ips", std::vector<std::string>{}),
                    j.value("needs_config_id", false), j.value("notes", "")};
      if (p.id.empty() || p.name.empty() || !ids.insert(p.id).second ||
          (p.doh_template.empty() && p.dot_host.empty()) ||
          (!p.doh_template.empty() && !ValidateDohTemplate(ReplaceId(p.doh_template, "configuration"))) ||
          (!p.dot_host.empty() && !ValidateDotHost(ReplaceId(p.dot_host, "configuration"))) ||
          (p.needs_config_id && p.doh_template.find("{id}") == p.doh_template.npos))
        throw std::invalid_argument("Invalid provider");
      for (const auto& ip : p.bootstrap_ips)
        if (!detail::IpLiteral(ip, false) && !detail::IpLiteral(ip, true))
          throw std::invalid_argument("Invalid bootstrap address");
      providers.push_back(std::move(p));
    }
    return providers;
  } catch (...) {
    detail::Fail(error, "Invalid DNS provider JSON or settings");
    return {};
  }
}

std::string ApplyConfigId(const DnsProvider& provider, std::string_view id) {
  if (provider.needs_config_id && id.empty()) return {};
  auto url = ReplaceId(provider.doh_template, UrlEncode(id));
  return ValidateDohTemplate(url) ? url : std::string{};
}

bool ValidateDohTemplate(std::string_view url, std::string* error) {
  if (error) error->clear();
  return DohUrl(url).has_value() || detail::Fail(error, "Expected HTTPS URL without userinfo or fragment");
}

bool ValidateDotHost(std::string_view host, std::string* error) {
  if (error) error->clear();
  return detail::Hostname(host) || detail::Fail(error, "Expected a bare DNS hostname");
}

std::string BuildQuery(std::string_view name, uint16_t qtype, uint16_t id) {
  if (!qtype || (name != "." && !detail::Hostname(name))) return {};
  std::string query;
  Put16(query, id);
  Put16(query, 0x0100);
  Put16(query, 1);
  query.append(6, '\0');
  for (const auto& label : Split(name, '.')) {
    query += static_cast<char>(label.size());
    query += label;
  }
  query += '\0';
  Put16(query, qtype);
  Put16(query, 1);
  return query;
}

DnsResponse ParseResponse(std::string_view bytes) {
  if (bytes.size() < 12 || bytes.size() > kMaxDnsMessage) return {};
  const auto flags = Get16(bytes, 2);
  if (!(flags & 0x8000) || (flags & 0x7a40)) return {};  // Query, opcode, TC or reserved bit.
  DnsResponse response;
  response.rcode = flags & 0x000f;
  size_t at = 12;
  for (uint16_t count = Get16(bytes, 4); count; --count) {
    if (!ReadName(bytes, at) || bytes.size() - at < 4) return {};
    at += 4;
  }
  for (size_t section = 6; section <= 10; section += 2)
    for (uint16_t count = Get16(bytes, section); count; --count)
      if (!AppendRecord(bytes, at, section == 6, response)) return {};
  if (at != bytes.size()) return {};
  if (response.rcode != 0) {
    response.addresses.clear();
    response.min_ttl = 0;
  }
  response.ok = response.rcode == 0;
  return response;
}

DohProbeResult ProbeDoh(std::string_view url, std::string_view name, int timeout_ms, std::string_view proxy) {
  using namespace std::chrono;
  const auto start = steady_clock::now();
  auto result = DoProbe(url, name, timeout_ms, proxy);
  result.ms = duration<double, std::milli>(steady_clock::now() - start).count();
  return result;
}

std::vector<RankedProvider> Rank(const std::vector<ProbeSample>& samples) {
  constexpr double alpha = 0.25;
  struct Measurements {
    RankedProvider rank;
    bool has_latency = false;
  };
  std::map<std::string, Measurements> providers;
  for (const auto& sample : samples) {
    auto [it, inserted] = providers.try_emplace(sample.provider_id);
    auto& [rank, has_latency] = it->second;
    const bool ok = sample.ok && std::isfinite(sample.ms) && sample.ms >= 0;
    rank.success_rate = inserted ? static_cast<double>(ok) :
        (1 - alpha) * rank.success_rate + alpha * static_cast<double>(ok);
    if (ok) {
      rank.ewma_ms = has_latency ? (1 - alpha) * rank.ewma_ms + alpha * sample.ms : sample.ms;
      has_latency = true;
    }
    rank.reachable = ok;
  }
  std::vector<RankedProvider> result;
  for (auto& [id, measurements] : providers) {
    auto& rank = measurements.rank;
    rank.provider_id = id;
    rank.adjusted_ms = rank.ewma_ms + 1000 * (1 - rank.success_rate);
    result.push_back(std::move(rank));
  }
  std::stable_sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
    if (a.reachable != b.reachable) return a.reachable;
    return a.adjusted_ms < b.adjusted_ms;
  });
  return result;
}

}  // namespace rb::net
