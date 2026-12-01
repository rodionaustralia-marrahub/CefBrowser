#include "test.h"

#include "mem/policy.h"

#include <algorithm>
#include <array>
#include <random>

using namespace rb::mem;

namespace {

constexpr int64_t kNow = 2'000'000;
constexpr Pressure kNormal{1000, 1000, 2000, 50};
constexpr Pressure kLow{90, 75, 2000, 80};
constexpr Pressure kCritical{19, 90, 2000, 95};

PolicyConfig Config() {
  PolicyConfig config;
  config.low_avail_phys = config.low_commit_free = 100;
  config.critical_avail_phys = config.critical_commit_free = 20;
  return config;
}

TabFacts Tab(int64_t id, int64_t idle = 0, int64_t memory = 0, int64_t gpu = 0) {
  TabFacts tab;
  tab.id = id;
  tab.loaded = true;
  tab.last_active_ms = kNow - idle;
  tab.private_bytes = memory;
  tab.gpu_bytes = gpu;
  return tab;
}

const Decision& Find(const std::vector<Decision>& decisions, int64_t id) {
  const auto it = std::find_if(decisions.begin(), decisions.end(),
                               [id](const auto& entry) { return entry.tab_id == id; });
  if (it == decisions.end()) throw std::runtime_error("Missing tab decision");
  return *it;
}

constexpr std::array kProtectors{
    &TabFacts::pinned_protected, &TabFacts::capturing, &TabFacts::webrtc,
    &TabFacts::downloading, &TabFacts::dirty_form, &TabFacts::devtools_open,
};

}  // namespace

TEST(mem_policy_pressure_boundaries) {
  const auto config = Config();
  CHECK(Classify(kNormal, config) == PressureLevel::Normal);
  CHECK(Classify(kLow, config) == PressureLevel::Low);
  CHECK(Classify(kCritical, config) == PressureLevel::Critical);
  CHECK(Classify({100, 100, 2000, 99}, config) == PressureLevel::Normal);
  CHECK(Classify({99, 100, 2000, 50}, config) == PressureLevel::Low);
  CHECK(Classify({100, 20, 2000, 50}, config) == PressureLevel::Low);
  CHECK(Classify({100, 19, 2000, 50}, config) == PressureLevel::Critical);
  CHECK(Classify({-1, 100, -1, -1}, config) == PressureLevel::Normal);
  CHECK(Classify({-1, 19, -1, -1}, config) == PressureLevel::Critical);
}

TEST(mem_policy_classification_and_protection) {
  const auto config = Config();
  auto tab = Tab(1, kNow);
  tab.frozen = true;
  for (auto protector : kProtectors) {
    tab.*protector = true;
    for (auto pressure : {kNormal, kLow, kCritical}) {
      const auto decision = Evaluate({tab}, pressure, config, kNow).at(0);
      CHECK(decision.state == TabState::Protected);
      CHECK(decision.action == Action::Unfreeze);
    }
    tab.*protector = false;
  }
  tab.pinned_protected = tab.playing_media = true;
  CHECK(Evaluate({tab}, kCritical, config, kNow).at(0).state == TabState::Media);
  tab.playing_media = false;
  tab.audible = true;
  CHECK(Evaluate({tab}, kCritical, config, kNow).at(0).action == Action::Unfreeze);
  CHECK(Evaluate({tab}, kCritical, config, kNow).at(0).state == TabState::Media);
  tab.is_active = true;
  CHECK(Evaluate({tab}, kCritical, config, kNow).at(0).state == TabState::Active);
  CHECK(Evaluate({tab}, kCritical, config, kNow).at(0).action == Action::Unfreeze);
  tab.frozen = false;
  CHECK(Evaluate({tab}, kCritical, config, kNow).at(0).action == Action::None);
  tab.audible = tab.pinned_protected = tab.is_active = tab.loaded = false;
  CHECK(Evaluate({tab}, kCritical, config, kNow).at(0).state == TabState::Discarded);
  CHECK(Evaluate({tab}, kCritical, config, kNow).at(0).action == Action::None);
}

TEST(mem_policy_normal_idle_and_switches) {
  auto config = Config();
  std::vector<TabFacts> tabs{Tab(1, 119999), Tab(2, 120000), Tab(3, 179999),
                             Tab(4, 1800000), Tab(5, 1800000), Tab(6, 1800000),
                             Tab(7, 1799999)};
  tabs[4].frozen = true;
  tabs[5].internal_page = true;
  tabs[2].frozen = true;
  auto decisions = Evaluate(tabs, kNormal, config, kNow);
  CHECK(Find(decisions, 1).action == Action::None);
  CHECK(Find(decisions, 2).action == Action::Freeze);
  CHECK(Find(decisions, 3).state == TabState::Frozen);
  CHECK(Find(decisions, 3).action == Action::None);
  CHECK(Find(decisions, 4).action == Action::Discard);
  CHECK(Find(decisions, 5).action == Action::Discard);
  CHECK(Find(decisions, 6).action == Action::Freeze);
  CHECK(Find(decisions, 7).action == Action::Freeze);
  CHECK(Find(decisions, 4).reason.find("1800000") != std::string::npos);
  CHECK_EQ(std::string(StateName(TabState::Frozen)), "Frozen");
  CHECK_EQ(std::string(ActionName(Action::Unfreeze)), "Unfreeze");

  config.freeze_enabled = false;
  decisions = Evaluate(tabs, kNormal, config, kNow);
  CHECK(Find(decisions, 2).action == Action::None);
  CHECK(Find(decisions, 5).action == Action::Discard);
  config.freeze_enabled = true;
  config.discard_enabled = false;
  config.max_loaded_tabs = 1;
  decisions = Evaluate(tabs, kLow, config, kNow);
  CHECK(Find(decisions, 1).action == Action::Freeze);
  CHECK(Find(decisions, 5).action == Action::None);
  config.enabled = false;
  tabs[4].is_active = true;
  for (const auto& decision : Evaluate(tabs, kCritical, config, kNow)) {
    CHECK(decision.action == Action::None);
    if (decision.tab_id == 5) CHECK(decision.state == TabState::Active);
  }
}

TEST(mem_policy_pressure_ranking_and_reclaim) {
  const auto config = Config();
  std::vector<TabFacts> tabs{Tab(1, 0, 8, 20), Tab(2, 60000, 13, 5),
                             Tab(3, 0, 5, 5), Tab(4, 0, 4, -1), Tab(5, 0, 0, 0)};
  tabs[1].frozen = true;
  tabs[2].internal_page = true;
  auto decisions = Evaluate(tabs, kLow, config, kNow);
  CHECK_EQ(decisions.at(0).tab_id, 2);
  CHECK_EQ(decisions.at(1).tab_id, 1);
  CHECK_EQ(decisions.at(2).tab_id, 3);
  CHECK(decisions.at(2).action == Action::Discard);
  CHECK(decisions.at(2).reason.find("private_bytes 5 bytes") != std::string::npos);
  CHECK(Find(decisions, 4).action == Action::Freeze);
  CHECK(Find(decisions, 5).action == Action::Freeze);
  decisions = Evaluate(tabs, {-1, 90, -1, -1}, config, kNow);
  CHECK(Find(decisions, 2).action == Action::Discard);
  CHECK(Find(decisions, 1).action == Action::Freeze);
  decisions = Evaluate(tabs, kCritical, config, kNow);
  CHECK_EQ(decisions.at(0).tab_id, 1);
  CHECK_EQ(decisions.at(1).tab_id, 2);
  for (const auto& decision : decisions) CHECK(decision.action == Action::Discard);
}

TEST(mem_policy_loaded_cap) {
  auto config = Config();
  config.max_loaded_tabs = 3;
  std::vector<TabFacts> tabs{Tab(1, 100), Tab(2, 400), Tab(3, 200),
                             Tab(4, 400), Tab(5, 500), Tab(6, 600)};
  tabs[3].is_active = true;
  tabs[4].frozen = true;
  tabs[5].loaded = false;
  const auto decisions = Evaluate(tabs, kNormal, config, kNow);
  CHECK_EQ(decisions.at(0).tab_id, 5);
  CHECK_EQ(decisions.at(1).tab_id, 2);
  CHECK(decisions.at(0).action == Action::Discard);
  CHECK(decisions.at(1).action == Action::Discard);
  CHECK(Find(decisions, 1).action == Action::None);
  CHECK(Find(decisions, 3).action == Action::None);
  CHECK(Find(decisions, 4).action == Action::None);
  CHECK(Find(decisions, 6).action == Action::None);
}

TEST(mem_policy_seeded_properties) {
  std::mt19937 random(578432);
  const auto flag = [&] { return random() % 8 == 0; };
  const auto config = Config();
  for (int trial = 0; trial < 2500; ++trial) {
    std::vector<TabFacts> tabs;
    const auto count = random() % 41;
    for (size_t index = 0; index < count; ++index) {
      auto tab = Tab(static_cast<int64_t>(index), random() % 3000000,
                     random() % 55, int64_t{random() % 55} - 1);
      tab.loaded = !flag();
      tab.frozen = flag();
      tab.is_active = flag();
      tab.audible = flag();
      tab.playing_media = flag();
      tab.internal_page = flag();
      for (auto protector : kProtectors) tab.*protector = flag();
      tabs.push_back(tab);
    }
    const Pressure low{20 + random() % 80, 20 + random() % 80, 2000, 85};
    for (const auto pressure : {kNormal, low, kCritical}) {
      const auto level = Classify(pressure, config);
      const auto first = Evaluate(tabs, pressure, config, kNow);
      const auto second = Evaluate(tabs, pressure, config, kNow);
      CHECK_EQ(first.size(), tabs.size());
      CHECK_EQ(first.size(), second.size());
      std::vector<bool> seen(tabs.size());
      int64_t reclaim = 0;
      const auto needed = std::max(100 - pressure.avail_phys, 100 - pressure.commit_free);
      for (size_t index = 0; index < first.size(); ++index) {
        const auto& decision = first[index];
        const auto& repeat = second.at(index);
        CHECK_EQ(decision.tab_id, repeat.tab_id);
        CHECK(decision.state == repeat.state);
        CHECK(decision.action == repeat.action);
        CHECK_EQ(decision.reason, repeat.reason);
        const auto id = static_cast<size_t>(decision.tab_id);
        CHECK(!seen.at(id));
        seen.at(id) = true;
        const auto& tab = tabs.at(id);
        const bool protected_tab = tab.is_active || tab.audible || tab.playing_media ||
            std::any_of(kProtectors.begin(), kProtectors.end(),
                        [&](auto protector) { return tab.*protector; });
        if (protected_tab) {
          CHECK(decision.action == (tab.frozen ? Action::Unfreeze : Action::None));
        } else if (tab.loaded && level == PressureLevel::Critical) {
          CHECK(decision.action == Action::Discard);
        }
        if (level == PressureLevel::Low && decision.action == Action::Discard) {
          CHECK(reclaim < needed);
          reclaim += tab.private_bytes;
        }
      }
      if (level == PressureLevel::Low && reclaim < needed) {
        for (const auto& decision : first) {
          if (decision.state == TabState::Background || decision.state == TabState::Frozen) {
            CHECK(decision.action == Action::Discard);
          }
        }
      }
    }
  }
}
