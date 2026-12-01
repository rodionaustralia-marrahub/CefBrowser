#pragma once
#include <cstdint>
#include <string>

namespace rb::media {

enum class Mode { Economy, Balanced, Extended, FullVideo, Adaptive };
struct NetMetrics {
  double throughput_kbps = 0, rtt_ms = 0, loss_pct = 0;
  int parallel_requests = 0;
  bool metered_or_proxy = false;
};
struct SysMetrics {
  int64_t free_ram_bytes = 0, free_commit_bytes = 0, free_disk_bytes = 0, cache_free_bytes = 0;
};
struct MediaInfo {
  double bitrate_kbps = 0, duration_sec = 0;
  int64_t total_bytes = -1;
  double position_sec = 0;
};
struct Budget {
  bool prefetch = false;
  double ahead_seconds = 0;
  int64_t ahead_bytes = 0;
  int parallel = 1;
  int64_t l1_bytes = 32LL << 20;
  int mse_video_mb = 150, mse_audio_mb = 12;
  bool whole_asset = false;
  std::string reason;
};

Budget ComputeBudget(Mode mode, const NetMetrics& network, const SysMetrics& system,
                     const MediaInfo& media);

}  // namespace rb::media

