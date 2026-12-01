#include "test.h"
#include "net/mode.h"
#include "net/scoring.h"

#include <algorithm>
#include <cmath>

using namespace rb::net;

TEST(net_profile_scoring_monotonicity_and_json) {
  ProfileStats base;
  CHECK_EQ(Score(base), 0.0);
  HttpProbeResult success;
  success.ok = true;
  success.kbps = 2500;
  success.ttfb_ms = 200;
  Update(base, success, 11);
  CHECK_EQ(base.samples, 1);
  CHECK_EQ(base.last_ok, 11);
  CHECK_EQ(base.ewma_kbps, 2500.0);
  CHECK_EQ(base.ewma_latency_ms, 200.0);
  auto faster = base;
  success.kbps = 5000;
  Update(faster, success, 12);
  CHECK(Score(faster) > Score(base));
  auto quicker = base;
  success.kbps = 2500;
  success.ttfb_ms = 50;
  Update(quicker, success, 12);
  CHECK(Score(quicker) > Score(base));
  auto failed = base;
  Update(failed, {}, 13);
  CHECK_EQ(failed.consecutive_failures, 1);
  CHECK_EQ(failed.last_fail, 13);
  CHECK(Score(failed) < Score(base));
  Update(failed, {}, 14);
  CHECK(Score(failed) > 0 && Score(failed) < Score(base));
  const auto previous = Score(failed);
  Update(failed, success, 15);
  CHECK_EQ(failed.consecutive_failures, 0);
  CHECK(Score(failed) > previous && Score(failed) <= 100);
  const auto j = ToJson(failed);
  auto restored = StatsFromJson(j);
  CHECK(restored && ToJson(*restored) == j);
  auto bad = j;
  bad["success_rate"] = 2;
  std::string error;
  CHECK(!StatsFromJson(bad, &error) && !error.empty());
}

TEST(net_meter_sliding_window) {
  using namespace std::chrono_literals;
  NetMeter meter;
  const auto t = NetMeter::Clock::time_point{} + 100s;
  meter.AddRequest(1000000, 1000, 120, t + 1s);
  meter.AddRequest(3000000, 2000, 80, t + 3s);
  meter.AddRequest(500000, 500, 100, t + 2500ms);
  meter.AddPing({4, 3, 25, 10}, t + 2s);
  meter.AddPing({2, 0, 100, 0}, t + 3s);
  const auto best = meter.Snapshot(t + 3s);
  CHECK(std::abs(best.throughput_kbps - 16000) < 0.001);
  CHECK_EQ(best.rtt_ms, 100.0);
  CHECK_EQ(best.loss_pct, 50.0);
  const auto partial = meter.Snapshot(t + 32s);
  CHECK(std::abs(partial.throughput_kbps - 16000) < 0.001);
  CHECK_EQ(partial.rtt_ms, 90.0);
  CHECK_EQ(partial.loss_pct, 100.0);
  const auto expired = meter.Snapshot(t + 33s);
  CHECK_EQ(expired.throughput_kbps, 0.0);
  CHECK_EQ(expired.rtt_ms, 0.0);
  CHECK_EQ(expired.loss_pct, 0.0);
}

TEST(net_mode_all_transitions_fail_closed) {
  const auto p = ParseProxyUri("socks5://relay.example:1080");
  CHECK(p);
  if (!p) return;
  const Strategy s{"new-dpi", "strategy", "user", {"--wf-tcp-out=443", "--filter-tcp=443"}, "", 0};
  using enum NetMode;
  const DnsChoice dns[] = {{DnsChoice::System, {}},
                           {DnsChoice::Doh, "https://dns.example/query{?dns}"}};
  for (auto from : {Direct, Proxy, Dpi}) {
    for (auto to : {Direct, Proxy, Dpi}) {
      for (const auto& from_dns : dns) {
        for (const auto& to_dns : dns) {
          const ModeState current{from, from_dns, "old"};
          ModeRequest request{to, to_dns, p, s, {}};
          const auto plan = Plan(current, request);
          CHECK(plan.allowed);
          if (plan.steps.empty()) {
            CHECK(from == Direct && to == Direct && from_dns == to_dns);
            continue;
          }
          const auto step = [&](std::string_view name) {
            return std::find(plan.steps.begin(), plan.steps.end(), name);
          };
          const auto end = plan.steps.end();
          CHECK_EQ(plan.steps.front(), "block-network");
          CHECK_EQ(plan.steps.back(), "unblock-network");
          CHECK((step("set-direct") != end) == (to == Direct && from != Direct));
          CHECK((step("clear-proxy") != end) == (from == Proxy && to != Proxy));
          if (from == Dpi && to == Proxy) CHECK(step("stop-dpi") < step("start-xray"));
          if (from == Proxy && to == Dpi) CHECK(step("stop-xray") < step("start-dpi"));
          if (to == Proxy) {
            CHECK(step("start-xray") < step("set-proxy") && step("set-proxy") < step("unblock-network"));
            if (to_dns.kind == DnsChoice::Doh) CHECK(plan.reason.find("Chromium") != plan.reason.npos);
          }
          if (to == Dpi) CHECK(step("start-dpi") < step("unblock-network"));
          if (from_dns != to_dns)
            CHECK(step(to_dns.kind == DnsChoice::Doh ? "set-doh" : "set-system-dns") < step("unblock-network"));
          // An executor that aborts at a failed start cannot hit an unblocking or direct step.
          if (to != Direct) {
            const auto start = step(to == Proxy ? "start-xray" : "start-dpi");
            CHECK(std::find(plan.steps.begin(), start, "unblock-network") == start);
            CHECK(std::find(plan.steps.begin(), start, "set-direct") == start);
          }
        }
      }
    }
  }
  CHECK(Plan({Proxy, {}, p->id}, {Proxy, {}, p, {}, {}}).steps.empty());
  CHECK(!Plan({}, {Proxy, {}, {}, {}, {}}).allowed);
  CHECK(!Plan({}, {Dpi, {}, {}, {}, {}}).allowed);
  auto invalid = s;
  invalid.args = {"--daemon"};
  CHECK(!Plan({}, {Dpi, {}, {}, invalid, {}}).allowed);
  auto bad_proxy = *p;
  bad_proxy.port = 0;
  CHECK(!Plan({}, {Proxy, {}, bad_proxy, {}, {}}).allowed);
  CHECK(!Plan({}, {Direct, {DnsChoice::Doh, "http://dns.example"}, {}, {}, {}}).allowed);
}
