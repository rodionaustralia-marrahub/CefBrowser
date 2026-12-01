#include "net/mode.h"
#include "net/dns.h"
#include "net/xray_config.h"

#include <algorithm>

namespace rb::net {
ModeDecision Plan(const ModeState& current, const ModeRequest& request) {
  ModeDecision decision;
  if (request.dns.kind == DnsChoice::Doh) {
    if (!ValidateDohTemplate(request.dns.doh_template, &decision.reason)) return decision;
  } else if (request.dns.kind != DnsChoice::System || !request.dns.doh_template.empty()) {
    decision.reason = "Invalid DNS choice";
    return decision;
  }
  std::string id;
  switch (request.mode) {
    case NetMode::Direct:
      break;
    case NetMode::Proxy:
      if (!request.proxy) {
        decision.reason = "Proxy mode requires a profile";
        return decision;
      }
      if (!ValidateForXray(*request.proxy, &decision.reason)) return decision;
      id = request.proxy->id;
      break;
    case NetMode::Dpi: {
      if (!request.strategy) {
        decision.reason = "DPI mode requires a validated strategy";
        return decision;
      }
      const auto issues = Validate(*request.strategy, request.strategy_context);
      const auto error = std::find_if(issues.begin(), issues.end(),
                                      [](const auto& issue) { return issue.severity == Issue::Error; });
      if (error != issues.end()) {
        decision.reason = error->message;
        return decision;
      }
      id = request.strategy->id;
      break;
    }
    default:
      decision.reason = "Invalid network mode";
      return decision;
  }

  decision.allowed = true;
  if (request.mode == NetMode::Proxy && request.dns.kind == DnsChoice::Doh)
    decision.reason = "The proxy resolves proxied hostnames. DoH covers Chromium's local DNS lookups only.";

  const bool mode_changed = current.mode != request.mode ||
      (request.mode != NetMode::Direct && (id.empty() || id != current.active_id));
  const bool dns_changed = current.dns != request.dns;
  if (!mode_changed && !dns_changed) return decision;

  auto& steps = decision.steps;
  steps.push_back("block-network");
  if (mode_changed) {
    if (current.mode == NetMode::Dpi) steps.push_back("stop-dpi");
    if (current.mode == NetMode::Proxy) steps.push_back("stop-xray");
    switch (request.mode) {
      case NetMode::Proxy:
        steps.insert(steps.end(), {"start-xray", "set-proxy", "disable-quic-hint"});
        break;
      case NetMode::Dpi:
        steps.push_back("start-dpi");
        if (current.mode == NetMode::Proxy)
          steps.insert(steps.end(), {"clear-proxy", "enable-quic-hint"});
        break;
      case NetMode::Direct:
        if (current.mode == NetMode::Proxy)
          steps.insert(steps.end(), {"clear-proxy", "enable-quic-hint"});
        steps.push_back("set-direct");
        break;
    }
  }
  if (dns_changed) steps.push_back(request.dns.kind == DnsChoice::Doh ? "set-doh" : "set-system-dns");
  steps.push_back("unblock-network");
  return decision;
}

}  // namespace rb::net
