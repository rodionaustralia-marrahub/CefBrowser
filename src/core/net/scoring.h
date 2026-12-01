#pragma once
#include "net/probe.h"
#include "json.hpp"

#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <vector>

namespace rb::net {
struct ProfileStats {
  int samples = 0;
  double ewma_latency_ms = 0, ewma_kbps = 0, success_rate = 0;
  int consecutive_failures = 0;
  int64_t last_ok = 0, last_fail = 0;
};

void Update(ProfileStats& stats, const HttpProbeResult& probe, int64_t now);
double Score(const ProfileStats& stats);
nlohmann::json ToJson(const ProfileStats& stats);
std::optional<ProfileStats> StatsFromJson(const nlohmann::json& json, std::string* error = nullptr);

struct NetQuality {
  double throughput_kbps = 0, rtt_ms = 0, loss_pct = 0;
};

class NetMeter {
 public:
  using Clock = std::chrono::steady_clock;
  // Bytes are attributed uniformly over the measured request duration.
  void AddRequest(size_t bytes, double duration_ms, double ttfb_ms,
                  Clock::time_point finished = Clock::now());
  void AddPing(const PingResult& ping, Clock::time_point finished = Clock::now());
  NetQuality Snapshot(Clock::time_point now = Clock::now());

 private:
  struct Request { size_t bytes; double duration_ms, ttfb_ms; Clock::time_point finished; };
  struct Echoes { int sent, received; Clock::time_point finished; };
  void Prune(Clock::time_point now);
  std::mutex mutex_;
  std::vector<Request> requests_;
  std::vector<Echoes> pings_;
};
}
