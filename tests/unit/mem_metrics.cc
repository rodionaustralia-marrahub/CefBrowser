#include "test.h"

#include "common/util.h"
#include "mem/metrics.h"

#include <windows.h>

#include <limits>
#include <regex>

using namespace rb::mem;

TEST(mem_metrics_sample_live_process_and_unknown_pid) {
  ProcSampler sampler;
  const auto pid = GetCurrentProcessId();
  const auto first = sampler.Sample(pid);
  CHECK_EQ(first.pid, pid);
  CHECK(first.alive);
  CHECK(first.private_bytes > 0);
  CHECK(first.working_set > 0);
  CHECK_EQ(first.cpu_pct, -1);
  CHECK_EQ(first.gpu_dedicated_bytes, -1);
  CHECK_EQ(first.gpu_shared_bytes, -1);
  sampler.RefreshGpu();
  const auto next = sampler.Sample(pid);
  CHECK(next.alive);
  CHECK(next.cpu_pct >= 0 && next.cpu_pct <= 100);
  CHECK(next.gpu_dedicated_bytes >= -1);
  CHECK(next.gpu_shared_bytes >= -1);
  const auto gone = sampler.Sample(std::numeric_limits<uint32_t>::max());
  CHECK(!gone.alive);
  CHECK_EQ(gone.private_bytes, -1);
  CHECK_EQ(gone.gpu_dedicated_bytes, -1);
}

TEST(mem_metrics_system_totals_and_disk_space) {
  const auto first = SampleSystem();
  CHECK(first.total_phys > 0);
  CHECK(first.avail_phys >= 0 && first.avail_phys <= first.total_phys);
  CHECK(first.commit_limit > 0);
  CHECK(first.commit_total >= 0 && first.commit_total <= first.commit_limit);
  CHECK_EQ(first.commit_free, first.commit_limit - first.commit_total);
  CHECK(first.memory_load_pct >= 0 && first.memory_load_pct <= 100);
  Sleep(40);
  const auto next = SampleSystem();
  CHECK(next.cpu_pct >= 0 && next.cpu_pct <= 100);
  const auto dir = rbtest::TempDir("mem_metrics_disk");
  CHECK(DiskFreeBytes(dir) > 0);
  CHECK_EQ(DiskFreeBytes(dir / "missing"), -1);
}

TEST(mem_metrics_never_trim_working_sets) {
  const std::regex forbidden(R"(\b(?:EmptyWorkingSet|SetProcessWorkingSetSize\w*|K32EmptyWorkingSet)\b)");
  size_t scanned = 0;
  for (const auto& entry : std::filesystem::recursive_directory_iterator("src/core/mem")) {
    if (!entry.is_regular_file()) continue;
    const auto source = rb::ReadFile(entry.path());
    CHECK(source.has_value());
    if (source) CHECK(!std::regex_search(*source, forbidden));
    ++scanned;
  }
  CHECK(scanned >= 4);
}
