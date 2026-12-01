#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace rb::mem {

enum class TabState { Active, Background, Frozen, Discarded, Protected, Media };
struct TabFacts {
  int64_t id = 0;
  bool is_active = false;
  bool loaded = false;
  bool frozen = false;
  bool pinned_protected = false;
  bool audible = false;
  bool playing_media = false;
  bool capturing = false;
  bool webrtc = false;
  bool downloading = false;
  bool dirty_form = false;
  bool devtools_open = false;
  bool internal_page = false;
  int64_t last_active_ms = 0;
  int64_t private_bytes = 0;
  double cpu_pct = 0;
  int64_t gpu_bytes = 0;
};
struct Pressure {
  // A negative reading is unavailable and does not trigger pressure.
  int64_t avail_phys, commit_free, total_phys;
  int memory_load_pct;
};
struct PolicyConfig {
  bool enabled = true;
  int freeze_after_sec = 120;
  int discard_after_sec = 1800;
  int64_t low_avail_phys = 1500LL << 20;
  int64_t critical_avail_phys = 700LL << 20;
  int64_t low_commit_free = 4LL << 30;
  int64_t critical_commit_free = 2LL << 30;
  int max_loaded_tabs = 0;
  bool freeze_enabled = true;
  bool discard_enabled = true;
};
enum class Action { None, Freeze, Unfreeze, Discard };
struct Decision {
  int64_t tab_id;
  TabState state;
  Action action;
  std::string reason;
};
enum class PressureLevel { Normal, Low, Critical };

// Pass one entry per tab. Discards are returned first, in selection order.
std::vector<Decision> Evaluate(const std::vector<TabFacts>& tabs,
                               const Pressure& pressure,
                               const PolicyConfig& config, int64_t now_ms);
PressureLevel Classify(const Pressure& pressure, const PolicyConfig& config);
const char* StateName(TabState state);
const char* ActionName(Action action);

}  // namespace rb::mem
