#include "mem/policy.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace rb::mem {
namespace {

TabState TabClassification(const TabFacts& tab) {
  if (tab.is_active) return TabState::Active;
  if (tab.audible || tab.playing_media) return TabState::Media;
  if (tab.pinned_protected || tab.capturing || tab.webrtc || tab.downloading ||
      tab.dirty_form || tab.devtools_open) return TabState::Protected;
  if (!tab.loaded) return TabState::Discarded;
  return tab.frozen ? TabState::Frozen : TabState::Background;
}

int64_t Gap(int64_t later, int64_t earlier) {
  if (later <= earlier) return 0;
  if (earlier < 0 && later > (std::numeric_limits<int64_t>::max)() + earlier) {
    return (std::numeric_limits<int64_t>::max)();
  }
  return later - earlier;
}

struct Candidate {
  size_t index;
  int64_t idle_ms;
  int64_t private_bytes;
  uint64_t cost;
};

bool Below(int64_t measured, int64_t threshold) {
  return measured >= 0 && measured < threshold;
}

}  // namespace

PressureLevel Classify(const Pressure& pressure, const PolicyConfig& config) {
  if (Below(pressure.avail_phys, config.critical_avail_phys) ||
      Below(pressure.commit_free, config.critical_commit_free)) return PressureLevel::Critical;
  if (Below(pressure.avail_phys, config.low_avail_phys) ||
      Below(pressure.commit_free, config.low_commit_free)) return PressureLevel::Low;
  return PressureLevel::Normal;
}

std::vector<Decision> Evaluate(const std::vector<TabFacts>& tabs,
                               const Pressure& pressure,
                               const PolicyConfig& config, int64_t now_ms) try {
  const auto level = Classify(pressure, config);
  const auto freeze_ms = int64_t{config.freeze_after_sec} * 1000;
  const auto discard_ms = int64_t{config.discard_after_sec} * 1000;
  std::vector<Decision> decisions;
  std::vector<Candidate> eligible;
  size_t loaded = 0;
  decisions.reserve(tabs.size());
  for (const auto& tab : tabs) {
    const auto state = TabClassification(tab);
    const auto index = decisions.size();
    decisions.push_back({tab.id, state, Action::None, StateName(state)});
    auto& decision = decisions.back();
    if (tab.loaded) ++loaded;
    if (!config.enabled) {
      decision.reason = "Memory policy disabled";
      continue;
    }
    if (state == TabState::Active || state == TabState::Media || state == TabState::Protected) {
      if (tab.frozen) {
        decision.action = Action::Unfreeze;
        decision.reason = std::string("Frozen tab is now ") + StateName(state);
      }
      continue;
    }
    if (state == TabState::Discarded) continue;
    const auto idle = Gap(now_ms, tab.last_active_ms);
    const auto private_bytes = std::max(int64_t{0}, tab.private_bytes);
    const auto cost = static_cast<uint64_t>(private_bytes) +
                      static_cast<uint64_t>(std::max(int64_t{0}, tab.gpu_bytes));
    eligible.push_back({index, idle, private_bytes, cost});
    if (state == TabState::Background && config.freeze_enabled &&
        (idle >= freeze_ms || level != PressureLevel::Normal)) {
      decision.action = Action::Freeze;
      decision.reason = level == PressureLevel::Normal
          ? "Idle " + std::to_string(idle) + " ms reached freeze threshold " +
                std::to_string(freeze_ms) + " ms"
          : "Memory pressure: " + std::to_string(pressure.avail_phys) +
                " available physical bytes, " + std::to_string(pressure.commit_free) +
                " free commit bytes";
    }
  }

  std::vector<Decision> result;
  result.reserve(tabs.size());
  const auto discard = [&](const Candidate& candidate, std::string reason) {
    auto& decision = decisions[candidate.index];
    decision.action = Action::Discard;
    decision.reason = std::move(reason);
    result.push_back(std::move(decision));
    --loaded;
  };
  if (config.enabled && config.discard_enabled) {
    if (level == PressureLevel::Normal) {
      for (const auto& candidate : eligible) {
        if (!tabs[candidate.index].internal_page && candidate.idle_ms >= discard_ms) {
          discard(candidate, "Idle " + std::to_string(candidate.idle_ms) +
                                 " ms reached discard threshold " + std::to_string(discard_ms) + " ms");
        }
      }
    } else {
      const auto idle_weighted_cost = [](const Candidate& candidate) {
        return static_cast<double>(candidate.cost) *
               (1.0 + static_cast<double>(candidate.idle_ms) / 60000.0);
      };
      std::stable_sort(eligible.begin(), eligible.end(), [&](const auto& a, const auto& b) {
        return level == PressureLevel::Critical ? a.cost > b.cost
                                                : idle_weighted_cost(a) > idle_weighted_cost(b);
      });
      auto physical_needed = pressure.avail_phys >= 0 ? Gap(config.low_avail_phys, pressure.avail_phys) : 0;
      auto commit_needed = pressure.commit_free >= 0 ? Gap(config.low_commit_free, pressure.commit_free) : 0;
      for (const auto& candidate : eligible) {
        if (level == PressureLevel::Low && physical_needed == 0 && commit_needed == 0) break;
        discard(candidate, std::string(level == PressureLevel::Low ? "Low" : "Critical") +
                               " memory pressure, measured private and GPU cost " +
                               std::to_string(candidate.cost) + " bytes, idle " +
                               std::to_string(candidate.idle_ms) +
                               " ms, estimated reclaim from private_bytes " +
                               std::to_string(candidate.private_bytes) + " bytes; recovery needs " +
                               std::to_string(physical_needed) + " physical / " +
                               std::to_string(commit_needed) + " commit bytes");
        physical_needed = Gap(physical_needed, candidate.private_bytes);
        commit_needed = Gap(commit_needed, candidate.private_bytes);
      }
    }
    if (config.max_loaded_tabs > 0) {
      const auto cap = static_cast<size_t>(config.max_loaded_tabs);
      std::sort(eligible.begin(), eligible.end(), [&](const auto& a, const auto& b) {
        const auto a_last = tabs[a.index].last_active_ms;
        const auto b_last = tabs[b.index].last_active_ms;
        return a_last == b_last ? a.index < b.index : a_last < b_last;
      });
      for (const auto& candidate : eligible) {
        if (loaded <= cap) break;
        if (decisions[candidate.index].action == Action::Discard) continue;
        if (level == PressureLevel::Normal && tabs[candidate.index].internal_page) continue;
        discard(candidate, "Loaded tabs " + std::to_string(loaded) + " exceed cap " +
                               std::to_string(cap) + ", idle " +
                               std::to_string(candidate.idle_ms) + " ms");
      }
    }
  }
  for (auto& decision : decisions) {
    if (decision.action != Action::Discard) result.push_back(std::move(decision));
  }
  return result;
} catch (...) {
  return {};
}

const char* StateName(TabState state) {
  switch (state) {
    case TabState::Active: return "Active";
    case TabState::Background: return "Background";
    case TabState::Frozen: return "Frozen";
    case TabState::Discarded: return "Discarded";
    case TabState::Protected: return "Protected";
    case TabState::Media: return "Media";
  }
  return "Unknown";
}

const char* ActionName(Action action) {
  switch (action) {
    case Action::None: return "None";
    case Action::Freeze: return "Freeze";
    case Action::Unfreeze: return "Unfreeze";
    case Action::Discard: return "Discard";
  }
  return "Unknown";
}

}  // namespace rb::mem
