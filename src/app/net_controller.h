// ProxyHead: the single Network Control Center.
// Exactly one traffic mode is active: Direct | Proxy (Xray, local SOCKS5) | DPI (winws2 via the
// privileged helper). DNS (system or DoH) is a separate, explicit choice. Nothing here ever falls
// back to another mode on its own: a broken proxy means failing connections until the user decides.
#pragma once
#include <windows.h>

#include "core.h"
#include "net/dns.h"
#include "net/mode.h"
#include "net/proxy_profile.h"
#include "net/scoring.h"
#include "net/zapret.h"

namespace rbapp {

// GET a small text body (max 4 MB) through the browser's network stack, i.e. through the active mode. UI thread.
void FetchText(const std::string& url, std::function<void(bool, std::string)> done);

class NetController {
 public:
  NetController();
  ~NetController();
  void Start();
  void BeginShutdown();
  void Stop();
  // Applies the current proxy / WebRTC / prediction prefs to a request context (UI thread).
  void ApplyTo(CefRefPtr<CefRequestContext> ctx);
  bool proxy_mode() const { return state_.mode == rb::net::NetMode::Proxy; }

 private:
  struct ProfileRec {
    rb::net::ProxyProfile p;
    rb::net::ProfileStats stats;
  };
  struct Child {
    HANDLE process = nullptr, job = nullptr, wait = nullptr;
    DWORD pid = 0;
  };

  void RegisterIpc();
  void Load();
  void Save();
  json StateJson();
  json ProfileJson(const ProfileRec& r);
  ProfileRec* FindProfile(const std::string& id);
  const rb::net::Strategy* FindStrategy(const std::string& id);
  rb::net::ValidateContext ZapretContext();

  // mode switching
  bool SetMode(const std::string& mode, std::string* err, json* steps);
  void ApplyAll();
  void SetStatus(const std::string& status, const std::string& message);

  // xray
  bool SpawnXray(const rb::net::ProxyProfile& p, int socks, int http, const std::filesystem::path& log, Child* out, std::string* err);
  void KillChild(Child* c);
  bool StartProxy(std::string* err);
  void StopProxy();
  void OnXrayExit(int generation);
  static void CALLBACK ExitWaitCb(void* ctx, BOOLEAN);

  // dns
  void ApplyDns();
  std::string ResolveDohTemplate(std::string* label);
  void RankDns(std::function<void()> done);

  // dpi helper
  json Helper(const json& request, bool launch_if_missing);
  bool StartDpi(const rb::net::Strategy& s, std::string* err);
  void StopDpi();
  void DpiSafetyCheck();
  void Evaluate(std::vector<std::string> ids);

  void MonitorTick();
  void PostNet(std::function<void()> fn);
  void AddProfiles(std::vector<rb::net::ProxyProfile> list, int* added);
  void FetchSubscription(const std::string& url, std::function<void(bool, std::string)> done);

  std::vector<ProfileRec> profiles_;
  std::vector<std::string> subscriptions_;
  std::vector<rb::net::Strategy> library_, user_strategies_;
  std::vector<rb::net::DnsProvider> providers_;
  std::vector<rb::net::RankedProvider> dns_rank_;
  rb::net::ModeState state_;
  std::string status_ = "direct", message_, dns_label_, dns_template_;
  Child xray_;
  int xray_generation_ = 0, socks_port_ = 0, http_port_ = 0, restart_attempts_ = 0;
  std::string dpi_strategy_;
  bool dpi_running_ = false, evaluating_ = false;
  int monitor_failures_ = 0;
  json last_diag_ = json::array();
  json last_eval_;
  HANDLE helper_pipe_ = INVALID_HANDLE_VALUE;
  std::mutex helper_mu_;
  CefRefPtr<CefThread> thread_;
  CefRefPtr<CefTaskRunner> runner_;
  std::unique_ptr<rb::net::StrategyHistory> history_;
  bool running_ = false, shutting_down_ = false;
};

}  // namespace rbapp
