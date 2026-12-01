#include "mem/metrics.h"

#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <psapi.h>

#include <algorithm>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <vector>

namespace rb::mem {
namespace {

uint64_t Ticks(FILETIME time) {
  return (uint64_t{time.dwHighDateTime} << 32) | time.dwLowDateTime;
}

double Percent(double used, double total) {
  return std::clamp(100.0 * used / total, 0.0, 100.0);
}

struct ProcessCloser {
  void operator()(void* handle) const { CloseHandle(handle); }
};
struct QueryCloser {
  void operator()(void* query) const { PdhCloseQuery(query); }
};

std::wstring LocalizedPath(PDH_HQUERY query, const wchar_t* english) {
  PDH_HCOUNTER counter = nullptr;
  if (PdhAddEnglishCounterW(query, english, 0, &counter) != ERROR_SUCCESS) return {};
  DWORD bytes = 0;
  if (PdhGetCounterInfoW(counter, FALSE, &bytes, nullptr) != PDH_MORE_DATA) return {};
  std::vector<uint64_t> storage((bytes + sizeof(uint64_t) - 1) / sizeof(uint64_t));
  auto* info = reinterpret_cast<PDH_COUNTER_INFO_W*>(storage.data());
  if (PdhGetCounterInfoW(counter, FALSE, &bytes, info) != ERROR_SUCCESS) return {};
  std::wstring path(info->szFullPath);
  PdhRemoveCounter(counter);
  return path;
}

std::wstring_view CounterName(std::wstring_view path) {
  return path.substr(path.find_last_of(L'\\') + 1);
}

std::optional<uint32_t> CounterPid(std::wstring_view path) {
  auto start = path.find(L"(pid_");
  if (start == std::wstring_view::npos) return std::nullopt;
  start += 5;
  uint64_t pid = 0;
  auto end = start;
  while (end < path.size() && path[end] >= L'0' && path[end] <= L'9') {
    pid = pid * 10 + static_cast<unsigned>(path[end++] - L'0');
    if (pid > std::numeric_limits<uint32_t>::max()) return std::nullopt;
  }
  if (end == start || end == path.size() || (path[end] != L'_' && path[end] != L')')) {
    return std::nullopt;
  }
  return static_cast<uint32_t>(pid);
}

int64_t GpuValue(const std::unordered_map<uint32_t, int64_t>& values, bool available, uint32_t pid) {
  if (const auto it = values.find(pid); it != values.end()) return it->second;
  return available ? 0 : -1;
}

}  // namespace

ProcSample ProcSampler::Sample(uint32_t pid) try {
  ProcSample sample{pid, -1, -1, -1, -1, -1, false};
  std::unique_ptr<void, ProcessCloser> process(
      OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid));
  if (!process || WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT) {
    previous_.erase(pid);
    return sample;
  }
  sample.alive = true;
  PROCESS_MEMORY_COUNTERS_EX memory{};
  memory.cb = sizeof(memory);
  if (GetProcessMemoryInfo(process.get(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),
                           sizeof(memory))) {
    sample.private_bytes = static_cast<int64_t>(memory.PrivateUsage);
    sample.working_set = static_cast<int64_t>(memory.WorkingSetSize);
  }
  FILETIME creation{}, exit{}, kernel{}, user{};
  if (GetProcessTimes(process.get(), &creation, &exit, &kernel, &user)) {
    const CpuBaseline current{Ticks(creation), Ticks(kernel) + Ticks(user),
                              std::chrono::steady_clock::now()};
    if (const auto prev = previous_.find(pid); prev != previous_.end() &&
        prev->second.creation == current.creation && current.ticks >= prev->second.ticks) {
      const auto elapsed = std::chrono::duration<double>(current.wall - prev->second.wall).count();
      const auto cpus = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
      if (elapsed > 0 && cpus > 0) {
        sample.cpu_pct = Percent(static_cast<double>(current.ticks - prev->second.ticks) / 1e7,
                                 elapsed * cpus);
      }
    }
    previous_.insert_or_assign(pid, current);
  } else {
    previous_.erase(pid);
  }
  sample.gpu_dedicated_bytes = GpuValue(gpu_dedicated_, dedicated_available_, pid);
  sample.gpu_shared_bytes = GpuValue(gpu_shared_, shared_available_, pid);
  return sample;
} catch (...) {
  return {pid, -1, -1, -1, -1, -1, false};
}

void ProcSampler::RefreshGpu() try {
  gpu_dedicated_.clear();
  gpu_shared_.clear();
  dedicated_available_ = shared_available_ = false;
  PDH_HQUERY handle = nullptr;
  if (PdhOpenQueryW(nullptr, 0, &handle) != ERROR_SUCCESS) return;
  std::unique_ptr<void, QueryCloser> query(handle);
  const auto dedicated = LocalizedPath(handle, LR"(\GPU Process Memory(pid_*)\Dedicated Usage)");
  const auto shared = LocalizedPath(handle, LR"(\GPU Process Memory(pid_*)\Shared Usage)");
  const auto& localized = dedicated.empty() ? shared : dedicated;
  if (localized.empty()) return;
  const auto wildcard = localized.substr(0, localized.find_last_of(L'\\') + 1) + L"*";
  DWORD length = 0;
  if (PdhExpandWildCardPathW(nullptr, wildcard.c_str(), nullptr, &length, 0) != PDH_MORE_DATA) {
    return;
  }
  std::vector<wchar_t> paths(length);
  if (PdhExpandWildCardPathW(nullptr, wildcard.c_str(), paths.data(), &length, 0) != ERROR_SUCCESS) {
    return;
  }

  struct Counter {
    uint32_t pid;
    PDH_HCOUNTER handle;
    bool dedicated;
  };
  std::vector<Counter> counters;
  for (const auto* path = paths.data(); *path;) {
    const std::wstring_view entry(path);
    path += entry.size() + 1;
    const auto name = CounterName(entry);
    const bool is_dedicated = !dedicated.empty() && name == CounterName(dedicated);
    if (!is_dedicated && (shared.empty() || name != CounterName(shared))) continue;
    const auto pid = CounterPid(entry);
    if (!pid) continue;
    PDH_HCOUNTER counter = nullptr;
    // Retain failed instances so a partial sum is never reported as a measurement.
    if (PdhAddCounterW(handle, entry.data(), 0, &counter) != ERROR_SUCCESS) counter = nullptr;
    counters.push_back({*pid, counter, is_dedicated});
  }
  if (counters.empty() || PdhCollectQueryData(handle) != ERROR_SUCCESS) return;
  for (const auto& counter : counters) {
    auto& values = counter.dedicated ? gpu_dedicated_ : gpu_shared_;
    auto& available = counter.dedicated ? dedicated_available_ : shared_available_;
    auto& bytes = values[counter.pid];
    PDH_FMT_COUNTERVALUE value{};
    if (counter.handle &&
        PdhGetFormattedCounterValue(counter.handle, PDH_FMT_LARGE | PDH_FMT_NOSCALE, nullptr,
                                    &value) == ERROR_SUCCESS &&
        (value.CStatus == PDH_CSTATUS_VALID_DATA || value.CStatus == PDH_CSTATUS_NEW_DATA) &&
        value.largeValue >= 0) {
      available = true;
      if (bytes >= 0 && value.largeValue <= std::numeric_limits<int64_t>::max() - bytes) {
        bytes += value.largeValue;
      } else {
        bytes = -1;
      }
    } else {
      bytes = -1;
    }
  }
} catch (...) {
  gpu_dedicated_.clear();
  gpu_shared_.clear();
  dedicated_available_ = shared_available_ = false;
}

SysSample SampleSystem() {
  SysSample sample{-1, -1, -1, -1, -1, -1, -1};
  MEMORYSTATUSEX memory{};
  memory.dwLength = sizeof(memory);
  if (GlobalMemoryStatusEx(&memory)) {
    sample.total_phys = static_cast<int64_t>(memory.ullTotalPhys);
    sample.avail_phys = static_cast<int64_t>(memory.ullAvailPhys);
    sample.memory_load_pct = static_cast<int>(memory.dwMemoryLoad);
  }
  PERFORMANCE_INFORMATION perf{};
  if (GetPerformanceInfo(&perf, sizeof(perf))) {
    sample.commit_total = static_cast<int64_t>(perf.CommitTotal * perf.PageSize);
    sample.commit_limit = static_cast<int64_t>(perf.CommitLimit * perf.PageSize);
    sample.commit_free = std::max(int64_t{0}, sample.commit_limit - sample.commit_total);
  }
  static std::mutex mutex;
  static uint64_t previous_total = 0, previous_idle = 0;
  try {
    std::lock_guard lock(mutex);
    FILETIME idle{}, kernel{}, user{};
    if (GetSystemTimes(&idle, &kernel, &user)) {
      const auto total = Ticks(kernel) + Ticks(user);
      const auto idle_ticks = Ticks(idle);
      if (previous_total && total > previous_total && idle_ticks >= previous_idle) {
        const auto elapsed = total - previous_total;
        const auto idle_delta = std::min(elapsed, idle_ticks - previous_idle);
        sample.cpu_pct = Percent(static_cast<double>(elapsed - idle_delta),
                                 static_cast<double>(elapsed));
      }
      previous_total = total;
      previous_idle = idle_ticks;
    }
  } catch (...) {
    return sample;
  }
  return sample;
}

int64_t DiskFreeBytes(const std::filesystem::path& path) {
  ULARGE_INTEGER available{};
  if (!GetDiskFreeSpaceExW(path.c_str(), &available, nullptr, nullptr)) return -1;
  return static_cast<int64_t>(std::min<uint64_t>(available.QuadPart,
                                                 std::numeric_limits<int64_t>::max()));
}

}  // namespace rb::mem
