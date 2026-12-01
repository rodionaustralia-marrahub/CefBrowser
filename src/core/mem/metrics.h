#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <unordered_map>

namespace rb::mem {

// Unavailable measurements, including CPU without a baseline, are -1.
struct ProcSample {
  uint32_t pid;
  int64_t private_bytes, working_set;
  double cpu_pct;
  int64_t gpu_dedicated_bytes, gpu_shared_bytes;
  bool alive;
};

// Use from a single thread. Refresh GPU counters once per sampling cycle.
class ProcSampler {
 public:
  ProcSample Sample(uint32_t pid);
  void RefreshGpu();

 private:
  struct CpuBaseline {
    uint64_t creation, ticks;
    std::chrono::steady_clock::time_point wall;
  };
  std::unordered_map<uint32_t, CpuBaseline> previous_;
  std::unordered_map<uint32_t, int64_t> gpu_dedicated_, gpu_shared_;
  bool dedicated_available_ = false, shared_available_ = false;
};

struct SysSample {
  int64_t total_phys, avail_phys, commit_total, commit_limit, commit_free;
  int memory_load_pct;
  double cpu_pct;
};
// Thread safe. CPU is derived from the prior successful call. Missing values are -1.
SysSample SampleSystem();
// Bytes available to the caller, or -1 on failure.
int64_t DiskFreeBytes(const std::filesystem::path& path);

}  // namespace rb::mem
