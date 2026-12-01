#pragma once
#include "net/proxy_profile.h"
#include "net/zapret.h"

namespace rb::net {
enum class NetMode { Direct, Proxy, Dpi };

struct DnsChoice {
  enum Kind { System, Doh } kind = System;
  std::string doh_template;
  bool operator==(const DnsChoice&) const = default;
};

struct ModeState {
  NetMode mode = NetMode::Direct;
  DnsChoice dns;
  std::string active_id;
};

struct ModeRequest {
  NetMode mode = NetMode::Direct;
  DnsChoice dns;
  std::optional<ProxyProfile> proxy;
  std::optional<Strategy> strategy;
  ValidateContext strategy_context;
};

struct ModeDecision {
  bool allowed = false;
  std::string reason;
  std::vector<std::string> steps;
};

// Execute steps in order. Block traffic first and abort on the first failure,
// keeping traffic blocked until a complete plan succeeds. Publish state after success.
ModeDecision Plan(const ModeState& current, const ModeRequest& request);
}
