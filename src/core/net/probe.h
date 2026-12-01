#pragma once
#include <cstddef>
#include <string>
#include <string_view>

namespace rb::net {
struct HttpProbeResult {
  bool ok = false;
  int status = 0;
  double connect_ms = 0, ttfb_ms = 0, total_ms = 0;
  size_t bytes = 0;
  double kbps = 0;
  std::string error;
};

// Explicit direct access or named HTTP proxy. Redirects are disabled.
HttpProbeResult HttpProbe(std::string_view url, std::string_view proxy, int timeout_ms, size_t max_bytes);

struct PingResult {
  int sent = 0, received = 0;
  double loss_pct = 100, avg_ms = 0;
};
// ICMP is direct. The caller must choose whether it is appropriate for the active mode.
PingResult Ping(std::string_view host_or_ip, int count, int timeout_ms);
}
