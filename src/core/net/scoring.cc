#include "net/scoring.h"
#include "net/detail.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace rb::net {
using nlohmann::json;
namespace {
constexpr double kAlpha = 0.25;
constexpr auto kWindow = std::chrono::seconds(30);

double Nonnegative(double value) {
  return std::isfinite(value) && value >= 0 ? value : 0;
}

double Blend(double old_value, double sample) {
  return (1 - kAlpha) * old_value + kAlpha * sample;
}

int ReadCounter(const json& value) {
  if (!value.is_number_integer() || value < 0 || value > (std::numeric_limits<int>::max)())
    throw std::invalid_argument("Invalid counter");
  return value.get<int>();
}
}

void Update(ProfileStats& stats, const HttpProbeResult& probe, int64_t now) {
  stats.success_rate = stats.samples ? Blend(stats.success_rate, probe.ok ? 1.0 : 0.0) :
                                       (probe.ok ? 1.0 : 0.0);
  if (probe.ok) {
    const bool has_success = stats.samples > stats.consecutive_failures || stats.last_ok != 0;
    const auto latency = Nonnegative(probe.ttfb_ms);
    const auto speed = Nonnegative(probe.kbps);
    stats.ewma_latency_ms = has_success ? Blend(stats.ewma_latency_ms, latency) : latency;
    stats.ewma_kbps = has_success ? Blend(stats.ewma_kbps, speed) : speed;
    stats.consecutive_failures = 0;
    stats.last_ok = now;
  } else {
    if (stats.consecutive_failures < (std::numeric_limits<int>::max)()) ++stats.consecutive_failures;
    stats.last_fail = now;
  }
  if (stats.samples < (std::numeric_limits<int>::max)()) ++stats.samples;
}

double Score(const ProfileStats& stats) {
  if (stats.samples <= 0) return 0;
  const auto reach = std::clamp(Nonnegative(stats.success_rate), 0.0, 1.0);
  const auto speed = Nonnegative(stats.ewma_kbps);
  const auto latency = Nonnegative(stats.ewma_latency_ms);
  const auto stability = 1.0 / (1.0 + (std::max)(stats.consecutive_failures, 0) * 0.5);
  // Reserve zero for untested profiles. Failures affect both reachability and stability.
  return 1 + 99 * reach * (0.55 + 0.2 * (speed / (speed + 5000)) +
                            0.15 / (1 + latency / 200) + 0.1 * stability);
}

json ToJson(const ProfileStats& stats) {
  return {{"samples", stats.samples}, {"ewma_latency_ms", stats.ewma_latency_ms},
          {"ewma_kbps", stats.ewma_kbps}, {"success_rate", stats.success_rate},
          {"consecutive_failures", stats.consecutive_failures}, {"last_ok", stats.last_ok},
          {"last_fail", stats.last_fail}};
}

std::optional<ProfileStats> StatsFromJson(const json& j, std::string* error) {
  if (error) error->clear();
  try {
    ProfileStats s{ReadCounter(j.at("samples")), j.at("ewma_latency_ms").get<double>(),
                   j.at("ewma_kbps").get<double>(), j.at("success_rate").get<double>(),
                   ReadCounter(j.at("consecutive_failures")), j.at("last_ok").get<int64_t>(),
                   j.at("last_fail").get<int64_t>()};
    if (s.ewma_latency_ms != Nonnegative(s.ewma_latency_ms) || s.ewma_kbps != Nonnegative(s.ewma_kbps) ||
        s.success_rate != Nonnegative(s.success_rate) || s.success_rate > 1 ||
        s.consecutive_failures > s.samples || !j.at("last_ok").is_number_integer() ||
        !j.at("last_fail").is_number_integer()) throw std::invalid_argument("Invalid statistics");
    return s;
  } catch (...) {
    detail::Fail(error, "Invalid profile statistics");
    return {};
  }
}

void NetMeter::Prune(Clock::time_point now) {
  const auto cutoff = now - kWindow;
  const auto expired = [cutoff](const auto& sample) { return sample.finished <= cutoff; };
  std::erase_if(requests_, expired);
  std::erase_if(pings_, expired);
}

void NetMeter::AddRequest(size_t bytes, double duration_ms, double ttfb_ms, Clock::time_point finished) {
  std::lock_guard lock(mutex_);
  Prune(finished);
  requests_.push_back({bytes, Nonnegative(duration_ms), ttfb_ms, finished});
}

void NetMeter::AddPing(const PingResult& ping, Clock::time_point finished) {
  if (ping.sent <= 0 || ping.received < 0 || ping.received > ping.sent) return;
  std::lock_guard lock(mutex_);
  Prune(finished);
  pings_.push_back({ping.sent, ping.received, finished});
}

NetQuality NetMeter::Snapshot(Clock::time_point now) {
  using namespace std::chrono;
  using Millis = duration<double, std::milli>;
  std::lock_guard lock(mutex_);
  Prune(now);
  const auto start = now - kWindow;
  const auto first_bucket = floor<seconds>(start);
  std::array<double, kWindow.count() + 1> buckets{};
  std::vector<double> latencies;
  for (const auto& sample : requests_) {
    if (sample.finished > now) continue;
    if (std::isfinite(sample.ttfb_ms) && sample.ttfb_ms >= 0) latencies.push_back(sample.ttfb_ms);
    const auto finish_ms = Millis(sample.finished - first_bucket).count();
    const auto start_ms = (std::max)(Millis(start - first_bucket).count(), finish_ms - sample.duration_ms);
    if (sample.duration_ms == 0 || finish_ms == start_ms) {
      buckets[static_cast<size_t>(finish_ms / 1000)] += static_cast<double>(sample.bytes);
      continue;
    }
    for (size_t i = static_cast<size_t>(start_ms / 1000); i < buckets.size(); ++i) {
      const auto left = (std::max)(start_ms, 1000.0 * static_cast<double>(i));
      if (left >= finish_ms) break;
      const auto right = (std::min)(finish_ms, 1000.0 * static_cast<double>(i + 1));
      buckets[i] += static_cast<double>(sample.bytes) * ((right - left) / sample.duration_ms);
    }
  }
  NetQuality quality;
  quality.throughput_kbps = *std::max_element(buckets.begin(), buckets.end()) * 0.008;
  if (!latencies.empty()) {
    std::sort(latencies.begin(), latencies.end());
    quality.rtt_ms = latencies[(latencies.size() - 1) / 2] / 2 + latencies[latencies.size() / 2] / 2;
  }
  double sent = 0, received = 0;
  for (const auto& ping : pings_) {
    if (ping.finished > now) continue;
    sent += ping.sent;
    received += ping.received;
  }
  if (sent) quality.loss_pct = 100 * (sent - received) / sent;
  return quality;
}


}  // namespace rb::net
