#include "media/buffer_policy.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace rb::media {
namespace {

constexpr int64_t mb = 1LL << 20;
constexpr int64_t disk_reserve = 2LL << 30;

double Positive(double value) {
  return std::isfinite(value) && value > 0 ? value : 0;
}

int64_t ToBytes(double value) {
  constexpr auto max = (std::numeric_limits<int64_t>::max)();
  return value >= static_cast<double>(max) ? max : static_cast<int64_t>(value);
}

}  // namespace

Budget ComputeBudget(Mode mode, const NetMetrics& net, const SysMetrics& sys,
                     const MediaInfo& media) try {
  Budget budget;
  auto note = [&budget](const char* reason) {
    if (!budget.reason.empty()) budget.reason += ", ";
    budget.reason += reason;
  };
  const double duration = Positive(media.duration_sec);
  const double remaining = std::max(0.0, duration - Positive(media.position_sec));
  double bytes_per_second = Positive(media.bitrate_kbps) * 125;
  if (duration > 0 && media.total_bytes > 0 && bytes_per_second == 0)
    bytes_per_second = static_cast<double>(media.total_bytes) / duration;
  if (!std::isfinite(bytes_per_second)) bytes_per_second = 0;
  const double throughput = Positive(net.throughput_kbps);

  switch (mode) {
    case Mode::Economy:
      budget.reason = "Economy";
      return budget;
    case Mode::Balanced:
      budget = {true, 60, 0, 2, 64 * mb, 150, 12, false, "Balanced"};
      break;
    case Mode::Extended:
      budget = {true, 600, 0, 4, 256 * mb, 512, 64, false, "Extended"};
      break;
    case Mode::FullVideo:
      budget = {true, duration > 0 ? remaining : 600, 0, 6, 256 * mb, 1024, 128, false, "FullVideo"};
      if (media.total_bytes < 0) note("whole asset size unknown");
      break;
    case Mode::Adaptive: {
      budget = {true, 60, 0, 4, 128 * mb, 300, 32, false, "Adaptive"};
      if (throughput > 0 && bytes_per_second > 0) {
        const auto ahead = 60 * (bytes_per_second / 125) / throughput;
        budget.ahead_seconds = std::clamp(ahead, 30.0, 300.0);
        if (ahead < 30 || ahead > 300) note("adaptive buffer time bound");
      }
      if (Positive(net.loss_pct) > 2) {
        budget.ahead_seconds += 120;
        note("loss");
      }
      if (Positive(net.rtt_ms) > 200) {
        budget.ahead_seconds += 60;
        note("high RTT");
      }
      if (net.metered_or_proxy && budget.ahead_seconds > 30) {
        budget.ahead_seconds = 30;
        note("metered or proxy");
      }
      break;
    }
  }
  if (net.parallel_requests >= 4 && budget.parallel > 1) {
    budget.parallel = std::max(1, budget.parallel - (net.parallel_requests - 3));
    note("parallel requests");
  }
  if (net.loss_pct > 2 && budget.parallel > 1) {
    budget.parallel = std::min(2, budget.parallel - 1);
    note("loss limits parallelism");
  }
  if (net.metered_or_proxy && budget.parallel > 1) {
    budget.parallel = 1;
    note("metered or proxy limits parallelism");
  }
  if (sys.free_ram_bytes < (2LL << 30) || sys.free_commit_bytes < (4LL << 30)) {
    budget.l1_bytes = 32 * mb;
    budget.mse_video_mb = 150;
    budget.mse_audio_mb = 12;
    if (sys.free_ram_bytes < (2LL << 30)) note("low RAM");
    if (sys.free_commit_bytes < (4LL << 30)) note("low commit");
  }
  if (duration > 0 && budget.ahead_seconds > remaining) {
    budget.ahead_seconds = remaining;
    note("remaining duration");
  }
  const auto disk = std::max(sys.free_disk_bytes, disk_reserve) - disk_reserve;
  const auto cache = std::max<int64_t>(0, sys.cache_free_bytes);
  const auto available = std::min(disk, cache);
  budget.whole_asset = mode == Mode::FullVideo && media.total_bytes > 0 && media.total_bytes <= available;
  if (bytes_per_second == 0 && media.total_bytes != 0 &&
      !(mode == Mode::FullVideo && media.total_bytes > 0)) {
    // Keep time-based modes bounded when the asset publishes no bitrate.
    bytes_per_second = std::clamp(throughput, 500.0, 4000.0) * 125;
    note("estimated bitrate");
  }
  int64_t requested = ToBytes(budget.ahead_seconds * bytes_per_second);
  if (mode == Mode::FullVideo && media.total_bytes >= 0) requested = media.total_bytes;
  if (mode != Mode::FullVideo && media.total_bytes >= 0 && requested > media.total_bytes) {
    requested = media.total_bytes;
    note("asset size");
  }
  if (requested > disk || disk == 0) note("disk reserve");
  if (requested > cache || cache == 0) note("cache space");
  budget.ahead_bytes = std::min(requested, available);
  if (budget.ahead_bytes < requested && bytes_per_second > 0)
    budget.ahead_seconds = std::min(budget.ahead_seconds, static_cast<double>(budget.ahead_bytes) / bytes_per_second);
  if (available == 0 || (budget.ahead_seconds == 0 && !budget.whole_asset) ||
      budget.ahead_bytes == 0) {
    budget.prefetch = false;
    budget.ahead_seconds = 0;
    budget.ahead_bytes = 0;
  }
  return budget;
} catch (...) { return {}; }

}  // namespace rb::media

