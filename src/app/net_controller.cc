#include "net_controller.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <shellapi.h>

#include "cache_engine.h"
#include "common/util.h"
#include "include/cef_preference.h"
#include "include/cef_urlrequest.h"
#include "ipc.h"
#include "net/pins.h"
#include "net/probe.h"
#include "net/secrets.h"
#include "net/xray_config.h"
#include "store/settings.h"

namespace rbapp {

using rb::net::NetMode;

namespace {

const char* ModeName(NetMode m) { return m == NetMode::Proxy ? "proxy" : m == NetMode::Dpi ? "dpi" : "direct"; }

int FreeLoopbackPort() {
  SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == INVALID_SOCKET) return 0;
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  int port = 0;
  int len = sizeof a;
  if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0 && getsockname(s, reinterpret_cast<sockaddr*>(&a), &len) == 0) port = ntohs(a.sin_port);
  closesocket(s);
  return port;
}

bool PortOpen(int port, int timeout_ms) {
  SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == INVALID_SOCKET) return false;
  u_long nb = 1;
  ioctlsocket(s, FIONBIO, &nb);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  a.sin_port = htons(static_cast<u_short>(port));
  connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a);
  fd_set w;
  FD_ZERO(&w);
  FD_SET(s, &w);
  timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
  bool ok = select(0, nullptr, &w, nullptr, &tv) == 1;
  closesocket(s);
  return ok;
}

bool TcpReachable(const std::string& host, int port, int timeout_ms, double* ms) {
  addrinfo hints{}, *res = nullptr;
  hints.ai_socktype = SOCK_STREAM;
  if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) return false;
  SOCKET s = socket(res->ai_family, SOCK_STREAM, IPPROTO_TCP);
  u_long nb = 1;
  ioctlsocket(s, FIONBIO, &nb);
  int64_t t0 = rb::NowMs();
  connect(s, res->ai_addr, static_cast<int>(res->ai_addrlen));
  fd_set w;
  FD_ZERO(&w);
  FD_SET(s, &w);
  timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
  bool ok = select(0, nullptr, &w, nullptr, &tv) == 1;
  if (ok) {
    int e = 0, l = sizeof e;
    getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&e), &l);
    ok = e == 0;
  }
  *ms = static_cast<double>(rb::NowMs() - t0);
  closesocket(s);
  freeaddrinfo(res);
  return ok;
}

bool HashIs(const std::filesystem::path& file, const char* pinned) {
  auto h = rb::Sha256File(file);
  return h && *h == pinned;
}

json StrategyJson(const rb::net::Strategy& s, const std::vector<rb::net::Issue>& issues) {
  json is = json::array();
  int errors = 0;
  for (auto& i : issues) {
    if (i.severity == rb::net::Issue::Error) ++errors;
    is.push_back({{"severity", i.severity == rb::net::Issue::Error ? "error" : "warning"}, {"arg", i.arg_index}, {"message", i.message}});
  }
  return {{"id", s.id}, {"name", s.name}, {"source", s.source}, {"args", s.args}, {"notes", s.notes}, {"created", s.created},
          {"issues", is}, {"valid", errors == 0}};
}

// Collects a small text body through the browser's own network stack (so it obeys the active mode).
class BodyClient : public CefURLRequestClient {
 public:
  explicit BodyClient(std::function<void(bool, std::string)> done) : done_(std::move(done)) {}
  void OnDownloadData(CefRefPtr<CefURLRequest> r, const void* data, size_t len) override {
    if (body_.size() + len > (4u << 20)) return r->Cancel();
    body_.append(static_cast<const char*>(data), len);
  }
  void OnRequestComplete(CefRefPtr<CefURLRequest> r) override {
    int status = r->GetResponse() ? r->GetResponse()->GetStatus() : 0;
    done_(r->GetRequestStatus() == UR_SUCCESS && status >= 200 && status < 300, std::move(body_));
  }
  void OnUploadProgress(CefRefPtr<CefURLRequest>, int64_t, int64_t) override {}
  void OnDownloadProgress(CefRefPtr<CefURLRequest>, int64_t, int64_t) override {}
  bool GetAuthCredentials(bool, const CefString&, int, const CefString&, const CefString&, CefRefPtr<CefAuthCallback>) override { return false; }

 private:
  std::function<void(bool, std::string)> done_;
  std::string body_;
  IMPLEMENT_REFCOUNTING(BodyClient);
};

struct ExitCtx {
  NetController* self;
  int generation;
};

void SetPref(CefRefPtr<CefPreferenceManager> pm, const char* name, CefRefPtr<CefValue> v) {
  CefString err;
  if (!pm->SetPreference(name, v, err)) rb::Log("net", std::string("pref ") + name + " not applied: " + err.ToString());
}
CefRefPtr<CefValue> StrValue(const std::string& s) {
  auto v = CefValue::Create();
  v->SetString(s);
  return v;
}
CefRefPtr<CefValue> IntValue(int i) {
  auto v = CefValue::Create();
  v->SetInt(i);
  return v;
}

}  // namespace

NetController::NetController() {
  WSADATA w;
  WSAStartup(MAKEWORD(2, 2), &w);
}
NetController::~NetController() { WSACleanup(); }

void NetController::PostNet(std::function<void()> fn) {
  if (CefRefPtr<CefTaskRunner> r = runner_) r->PostTask(new FnTask(std::move(fn)));
}

rb::net::ValidateContext NetController::ZapretContext() {
  rb::net::ValidateContext c;
  c.check_files = true;
  c.working_directory = GetPaths().exe_dir / "bin" / "flowseal" / "bin";
  return c;
}

void NetController::Load() {
  auto dir = GetPaths().profile_dir / "net";
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  history_ = std::make_unique<rb::net::StrategyHistory>(dir / "strategy-history.jsonl");
  if (auto text = rb::ReadFile(dir / "profiles.json")) {
    json j = json::parse(*text, nullptr, false);
    if (j.is_object()) {
      for (auto& pj : j.value("profiles", json::array())) {
        std::string err;
        auto p = rb::net::FromJson(pj.value("profile", json::object()), &err);
        if (!p) {
          rb::Log("net", "stored profile skipped: " + err);
          continue;
        }
        ProfileRec r{*p, {}};
        if (auto st = rb::net::StatsFromJson(pj.value("stats", json::object()))) r.stats = *st;
        profiles_.push_back(std::move(r));
      }
      subscriptions_ = j.value("subscriptions", std::vector<std::string>{});
    }
  }
  if (auto text = rb::ReadFile(dir / "strategies.json")) {
    user_strategies_ = rb::net::ImportJson(*text);
    // ImportJson gives every entry a fresh id (right for foreign files). This is our own file:
    // keep the ids, otherwise net.active_strategy points at nothing after a restart.
    json j = json::parse(*text, nullptr, false);
    if (j.is_object() && j["strategies"].is_array() && j["strategies"].size() == user_strategies_.size())
      for (size_t i = 0; i < user_strategies_.size(); ++i) {
        std::string id = j["strategies"][i].value("id", "");
        if (!id.empty()) user_strategies_[i].id = id;
        user_strategies_[i].source = "user";
      }
  }
  auto fs = GetPaths().exe_dir / "bin" / "flowseal";
  rb::net::BatVars vars;
  vars.bin = fs / "bin";
  vars.lists = fs / "lists";
  vars.lua = fs / "lua";
  vars.dp0 = fs;
  if (std::filesystem::exists(fs, ec)) library_ = rb::net::LoadFlowsealLibrary(fs, vars);
  // Stable ids: the loader makes random ones, and net.active_strategy must survive a restart.
  for (auto& s : library_) s.id = "flowseal:" + s.name;
  if (auto text = rb::ReadFile(GetPaths().exe_dir / "resources" / "dns_providers.json")) {
    std::string err;
    providers_ = rb::net::LoadProviders(*text, &err);
    if (providers_.empty()) rb::Log("net", "dns providers not loaded: " + err);
  }
}

void NetController::Save() {
  json arr = json::array();
  for (auto& r : profiles_) arr.push_back({{"profile", rb::net::ToJson(r.p, true)}, {"stats", rb::net::ToJson(r.stats)}});  // secrets go through DPAPI
  std::string data = json{{"profiles", arr}, {"subscriptions", subscriptions_}}.dump(1);
  auto dir = GetPaths().profile_dir / "net";
  std::string strategies = rb::net::ExportJson(user_strategies_);
  Core::Get()->PostStore([dir, data, strategies] {
    rb::WriteFileAtomic(dir / "profiles.json", data);
    rb::WriteFileAtomic(dir / "strategies.json", strategies);
  });
}

NetController::ProfileRec* NetController::FindProfile(const std::string& id) {
  for (auto& r : profiles_) if (r.p.id == id) return &r;
  return nullptr;
}

const rb::net::Strategy* NetController::FindStrategy(const std::string& id) {
  for (auto& s : user_strategies_) if (s.id == id) return &s;
  for (auto& s : library_) if (s.id == id || s.name == id) return &s;
  return nullptr;
}

void NetController::SetStatus(const std::string& status, const std::string& message) {
  status_ = status;
  message_ = message;
  rb::Log("net", "status " + status + (message.empty() ? "" : ": " + message));
  if (running_) Core::Get()->Emit("net", StateJson());
}

// ---------------------------------------------------------------- prefs
void NetController::ApplyTo(CefRefPtr<CefRequestContext> ctx) {
  auto d = CefDictionaryValue::Create();
  if (state_.mode == NetMode::Proxy) {
    d->SetString("mode", "fixed_servers");
    d->SetString("server", "socks5://127.0.0.1:" + std::to_string(socks_port_));  // socks5 = remote DNS, no local lookups
    // Chromium never proxies loopback addresses by default. The automated tests use a loopback
    // origin, so in test mode that implicit rule is removed to make the proxy path observable.
    if (CefCommandLine::GetGlobalCommandLine()->HasSwitch("rb-test-port")) d->SetString("bypass_list", "<-loopback>");
  } else {
    d->SetString("mode", "direct");  // explicit: no system proxy, no auto-detection
  }
  auto v = CefValue::Create();
  v->SetDictionary(d);
  SetPref(ctx, "proxy", v);
  // No UDP around the proxy (WebRTC), no speculative DNS/preconnect in any mode.
  SetPref(ctx, "webrtc.ip_handling_policy", StrValue(state_.mode == NetMode::Proxy ? "disable_non_proxied_udp" : "default"));
  SetPref(ctx, "net.network_prediction_options", IntValue(2));
  ctx->CloseAllConnections(new NoopCompletion);  // sockets opened under the previous mode must not be reused
}

void NetController::ApplyAll() {
  ApplyTo(Core::Get()->context(false));
  ApplyDns();
}

std::string NetController::ResolveDohTemplate(std::string* label) {
  auto& s = Core::Get()->settings();
  if (s.Get<std::string>("net.dns.mode") != "doh") {
    *label = "системный DNS";
    return {};
  }
  std::string provider = s.Get<std::string>("net.dns.provider");
  std::string custom = s.Get<std::string>("net.dns.custom_template");
  if (provider == "custom" || (provider.empty() && !custom.empty())) {
    std::string err;
    if (!rb::net::ValidateDohTemplate(custom, &err)) {
      *label = "ошибка: " + err;
      return {};
    }
    *label = "свой DoH";
    return custom;
  }
  if (provider == "auto" || provider.empty()) {
    for (auto& r : dns_rank_) {
      if (!r.reachable) continue;
      for (auto& p : providers_)
        if (p.id == r.provider_id && !p.needs_config_id) {
          *label = p.name + " (авто)";
          return p.doh_template;
        }
    }
    // nothing ranked yet: first provider that needs no id, stated openly
    for (auto& p : providers_)
      if (!p.needs_config_id && !p.doh_template.empty()) {
        *label = p.name + " (авто, без замера)";
        return p.doh_template;
      }
  }
  for (auto& p : providers_) {
    if (p.id != provider) continue;
    *label = p.name;
    if (!p.needs_config_id) return p.doh_template;
    std::string id = s.Get<std::string>("net.dns.config_id");
    if (id.empty()) {
      *label = p.name + ": нужен идентификатор";
      return {};
    }
    return rb::net::ApplyConfigId(p, id);
  }
  *label = "провайдер не найден";
  return {};
}

void NetController::ApplyDns() {
  dns_template_ = ResolveDohTemplate(&dns_label_);
  auto pm = CefPreferenceManager::GetGlobalPreferenceManager();
  bool doh = Core::Get()->settings().Get<std::string>("net.dns.mode") == "doh";
  if (doh && !dns_template_.empty()) {
    SetPref(pm, "dns_over_https.templates", StrValue(dns_template_));
    SetPref(pm, "dns_over_https.mode", StrValue("secure"));  // secure = never falls back to plain system DNS
  } else if (doh) {
    // DoH requested but unusable: keep it strict with no template rather than leak to system DNS silently.
    SetPref(pm, "dns_over_https.templates", StrValue(""));
    SetPref(pm, "dns_over_https.mode", StrValue("secure"));
  } else {
    SetPref(pm, "dns_over_https.mode", StrValue("off"));
    SetPref(pm, "dns_over_https.templates", StrValue(""));
  }
  state_.dns.kind = doh ? rb::net::DnsChoice::Doh : rb::net::DnsChoice::System;
  state_.dns.doh_template = dns_template_;
}

void NetController::RankDns(std::function<void()> done) {
  auto providers = providers_;
  std::string proxy = state_.mode == NetMode::Proxy && xray_.process ? "127.0.0.1:" + std::to_string(http_port_) : "";
  bool fail_closed = state_.mode == NetMode::Proxy && !xray_.process;
  PostNet([this, providers, proxy, fail_closed, done] {
    std::vector<rb::net::ProbeSample> samples;
    json detail = json::array();
    for (auto& p : providers) {
      if (p.needs_config_id || p.doh_template.empty()) continue;
      for (int i = 0; i < 2; ++i) {
        rb::net::DohProbeResult r;
        if (fail_closed) r.error = "прокси не запущен; прямые запросы в режиме прокси не делаются";
        else r = rb::net::ProbeDoh(p.doh_template, "example.com", 5000, proxy);
        samples.push_back({p.id, r.ok, r.ms});
        if (i == 0) detail.push_back({{"id", p.id}, {"ok", r.ok}, {"ms", r.ms}, {"status", r.http_status}, {"error", r.error}});
      }
    }
    auto rank = rb::net::Rank(samples);
    PostUI([this, rank, done] {
      dns_rank_ = rank;
      ApplyDns();
      if (done) done();
      Core::Get()->Emit("net", StateJson());
    });
  });
}

// ---------------------------------------------------------------- xray
bool NetController::SpawnXray(const rb::net::ProxyProfile& p, int socks, int http, const std::filesystem::path& log, Child* out, std::string* err) {
  auto exe = GetPaths().exe_dir / "bin" / "xray" / "xray.exe";
  if (!HashIs(exe, rb::net::pins::kXrayExe)) {
    *err = "xray.exe отсутствует или не совпадает с закреплённым хешем";
    return false;
  }
  if (!rb::net::ValidateForXray(p, err)) return false;
  rb::net::XrayOptions o;
  o.socks_port = socks;
  o.http_port = http;
  std::string config = rb::net::BuildXrayConfig(p, o);

  SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
  HANDLE in_r = nullptr, in_w = nullptr;
  if (!CreatePipe(&in_r, &in_w, &sa, 0)) {
    *err = "pipe";
    return false;
  }
  SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
  HANDLE logf = CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  // Only these handles are inherited by the child, nothing else from the browser process.
  HANDLE inherit[2] = {in_r, logf};
  SIZE_T size = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
  std::vector<char> attr(size);
  auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr.data());
  InitializeProcThreadAttributeList(list, 1, 0, &size);
  UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof inherit, nullptr, nullptr);
  STARTUPINFOEXW si{};
  si.StartupInfo.cb = sizeof si;
  si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  si.StartupInfo.hStdInput = in_r;
  si.StartupInfo.hStdOutput = logf;
  si.StartupInfo.hStdError = logf;
  si.lpAttributeList = list;
  // The config (with secrets) goes through stdin only; it is never written to disk.
  std::wstring cmd = L"\"" + exe.wstring() + L"\" run -c stdin: -format json";
  PROCESS_INFORMATION pi{};
  BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED, nullptr,
                           exe.parent_path().c_str(), &si.StartupInfo, &pi);
  DeleteProcThreadAttributeList(list);
  CloseHandle(in_r);
  if (logf != INVALID_HANDLE_VALUE) CloseHandle(logf);
  if (!ok) {
    CloseHandle(in_w);
    *err = "не удалось запустить xray (" + std::to_string(GetLastError()) + ")";
    return false;
  }
  out->job = CreateJobObjectW(nullptr, nullptr);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION jl{};
  jl.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;  // xray never outlives the browser
  SetInformationJobObject(out->job, JobObjectExtendedLimitInformation, &jl, sizeof jl);
  AssignProcessToJobObject(out->job, pi.hProcess);
  ResumeThread(pi.hThread);
  CloseHandle(pi.hThread);
  DWORD written = 0;
  WriteFile(in_w, config.data(), static_cast<DWORD>(config.size()), &written, nullptr);
  CloseHandle(in_w);
  SecureZeroMemory(config.data(), config.size());
  out->process = pi.hProcess;
  out->pid = pi.dwProcessId;
  return true;
}

void NetController::KillChild(Child* c) {
  if (c->wait) UnregisterWaitEx(c->wait, nullptr);
  if (c->process) {
    TerminateProcess(c->process, 0);
    CloseHandle(c->process);
  }
  if (c->job) CloseHandle(c->job);
  *c = Child();
}

void CALLBACK NetController::ExitWaitCb(void* ctx, BOOLEAN) {
  auto* e = static_cast<ExitCtx*>(ctx);
  NetController* self = e->self;
  int gen = e->generation;
  delete e;
  PostUI([self, gen] { self->OnXrayExit(gen); });
}

bool NetController::StartProxy(std::string* err) {
  ProfileRec* rec = FindProfile(Core::Get()->settings().Get<std::string>("net.active_profile"));
  if (!rec) {
    *err = "не выбран профиль прокси";
    return false;
  }
  StopProxy();
  if (!socks_port_) socks_port_ = FreeLoopbackPort();
  if (!http_port_) http_port_ = FreeLoopbackPort();
  ++xray_generation_;
  if (!SpawnXray(rec->p, socks_port_, http_port_, GetPaths().profile_dir / "logs" / "xray.log", &xray_, err)) return false;
  RegisterWaitForSingleObject(&xray_.wait, xray_.process, ExitWaitCb, new ExitCtx{this, xray_generation_}, INFINITE, WT_EXECUTEONLYONCE);
  state_.active_id = rec->p.id;
  SetStatus("starting", rb::net::Redacted(rec->p));
  int gen = xray_generation_, port = socks_port_;
  PostNet([this, gen, port] {
    bool up = false;
    for (int i = 0; i < 50 && !up; ++i) {
      up = PortOpen(port, 200);
      if (!up) Sleep(100);
    }
    PostUI([this, gen, up] {
      if (gen != xray_generation_ || state_.mode != NetMode::Proxy) return;
      if (up) {
        restart_attempts_ = 0;
        SetStatus("up", "");
      } else if (xray_.process) {
        SetStatus("error", "xray не открыл локальный порт; см. logs/xray.log");
      }
    });
  });
  return true;
}

void NetController::StopProxy() {
  ++xray_generation_;
  KillChild(&xray_);
}

void NetController::OnXrayExit(int generation) {
  if (generation != xray_generation_ || shutting_down_) return;
  KillChild(&xray_);
  if (state_.mode != NetMode::Proxy) return;
  // Fail closed: the proxy preference stays in place, so nothing leaves the machine directly.
  SetStatus("down", "процесс xray завершился; соединения блокируются до восстановления");
  if (!Core::Get()->settings().Get<bool>("net.auto_recover") || restart_attempts_ >= 5) return;
  int delay = std::min(15000, 1000 << restart_attempts_);
  ++restart_attempts_;
  int gen = xray_generation_;
  PostUIDelayed([this, gen] {
    if (gen != xray_generation_ || state_.mode != NetMode::Proxy || shutting_down_) return;
    std::string err;
    if (!StartProxy(&err)) SetStatus("down", "повторный запуск не удался: " + err);  // same profile, same mode
  }, delay);
}

// ---------------------------------------------------------------- DPI helper (elevated, isolated process)
json NetController::Helper(const json& request, bool launch_if_missing) {
  std::lock_guard lk(helper_mu_);
  std::wstring name = rb::net::pins::kHelperPipePrefix + std::to_wstring(GetCurrentProcessId());
  auto connect = [&] {
    if (helper_pipe_ != INVALID_HANDLE_VALUE) return true;
    helper_pipe_ = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (helper_pipe_ == INVALID_HANDLE_VALUE) return false;
    DWORD mode = PIPE_READMODE_MESSAGE;
    SetNamedPipeHandleState(helper_pipe_, &mode, nullptr, nullptr);
    return true;
  };
  if (!connect() && launch_if_missing) {
    // Explicit elevation prompt (UAC) for the helper only; the browser itself stays unprivileged.
    auto exe = GetPaths().exe_dir / "rb_netsvc.exe";
    std::wstring args = L"--parent " + std::to_wstring(GetCurrentProcessId());
    SHELLEXECUTEINFOW sei{sizeof sei};
    sei.lpVerb = L"runas";
    sei.lpFile = exe.c_str();
    sei.lpParameters = args.c_str();
    sei.nShow = SW_HIDE;
    sei.fMask = SEE_MASK_NOASYNC;
    if (!ShellExecuteExW(&sei)) return {{"ok", false}, {"error", "запуск привилегированного помощника отклонён или невозможен"}};
    for (int i = 0; i < 80 && !connect(); ++i) Sleep(100);
  }
  if (helper_pipe_ == INVALID_HANDLE_VALUE) return {{"ok", false}, {"error", "привилегированный помощник не запущен"}, {"noHelper", true}};
  std::string out = request.dump();
  std::string in(256 * 1024, '\0');
  DWORD got = 0;
  if (!TransactNamedPipe(helper_pipe_, out.data(), static_cast<DWORD>(out.size()), in.data(), static_cast<DWORD>(in.size()), &got, nullptr)) {
    CloseHandle(helper_pipe_);
    helper_pipe_ = INVALID_HANDLE_VALUE;
    return {{"ok", false}, {"error", "связь с помощником потеряна"}, {"noHelper", true}};
  }
  in.resize(got);
  json j = json::parse(in, nullptr, false);
  return j.is_object() ? j : json{{"ok", false}, {"error", "некорректный ответ помощника"}};
}

bool NetController::StartDpi(const rb::net::Strategy& s, std::string* err) {
  for (auto& i : rb::net::Validate(s, ZapretContext()))
    if (i.severity == rb::net::Issue::Error) {
      *err = "стратегия не прошла проверку: " + i.message;
      return false;
    }
  json r = Helper({{"cmd", "start"}, {"args", s.args}}, true);
  if (!r.value("ok", false)) {
    *err = r.value("error", "ошибка помощника");
    return false;
  }
  return true;
}

void NetController::StopDpi() {
  if (dpi_running_ || helper_pipe_ != INVALID_HANDLE_VALUE) Helper({{"cmd", "stop"}}, false);
  dpi_running_ = false;
}

// Fail-safe for the system-wide DPI mode: if the control target does not answer while winws2 runs
// and answers again once it is stopped, the strategy is the cause. It stays stopped and the mode
// is reported as plain Direct. Called on the UI thread; the probes run on the net thread.
void NetController::DpiSafetyCheck() {
  auto targets = rb::Split(Core::Get()->settings().Get<std::string>("net.probe_targets"), ',');
  if (targets.empty()) return;
  std::string target = rb::Trim(targets[0]);
  PostNet([this, target] {
    if (rb::net::HttpProbe(target, "", 6000, 64 * 1024).ok) return;
    Helper({{"cmd", "stop"}}, false);  // stop first, ask questions later
    bool ok_without = rb::net::HttpProbe(target, "", 6000, 64 * 1024).ok;
    PostUI([this, ok_without] {
      if (state_.mode != NetMode::Dpi || shutting_down_) return;
      std::string id = dpi_strategy_, err;
      const rb::net::Strategy* s = FindStrategy(id);
      dpi_running_ = false;
      if (!ok_without && s && StartDpi(*s, &err)) {
        dpi_running_ = true;  // the network is down with or without it: not the strategy's fault
        SetStatus("degraded", "нет связи ни со стратегией, ни без неё");
      } else {
        state_.mode = NetMode::Direct;
        state_.active_id.clear();
        dpi_strategy_.clear();
        Core::Get()->settings().Set("net.mode", "direct");
        std::string why = ok_without ? "со стратегией пропала связь, без неё связь есть" : err;
        history_->Append({rb::NowSec(), id, s ? s->name : id, rb::net::Record::Action::RolledBack, 0, "аварийная остановка: " + why});
        SetStatus("direct", "DPI-стратегия остановлена: " + why);
      }
      Core::Get()->Emit("net", StateJson());
    });
  });
}

// Tries strategies one by one, scores each against the DPI targets, applies the best and rolls
// back to the last good one when the result is clearly worse. Runs on the net thread.
void NetController::Evaluate(std::vector<std::string> ids) {
  std::vector<rb::net::Strategy> list;
  for (auto& id : ids) if (auto* s = FindStrategy(id)) list.push_back(*s);
  if (list.empty()) for (auto& s : library_) list.push_back(s);
  std::vector<std::string> targets = rb::Split(Core::Get()->settings().Get<std::string>("net.dpi_targets"), ',');
  std::string previous = dpi_strategy_;
  auto ctx = ZapretContext();
  evaluating_ = true;
  PostNet([this, list, targets, previous, ctx] {
    auto probe = [&] {
      std::vector<rb::net::EvalSample> v;
      for (auto& t : targets) {
        auto r = rb::net::HttpProbe(rb::Trim(t), "", 6000, 64 * 1024);
        v.push_back({rb::Trim(t), r.ok, r.ttfb_ms});
      }
      return v;
    };
    auto to_json = [](const std::vector<rb::net::EvalSample>& v) {
      json a = json::array();
      for (auto& e : v) a.push_back({{"target", e.target}, {"ok", e.ok}, {"ms", e.ms}});
      return a;
    };
    std::vector<rb::net::EvalSample> baseline = probe();  // whatever is active right now
    double best_score = -1;
    std::string best_id, error;
    json results = json::array();
    const auto started = rb::NowSec();
    bool time_limit = false;
    for (auto& s : list) {
      // The whole evaluation is time-boxed, and so is every candidate (the helper enforces the
      // second limit on its own, even if this process hangs or dies).
      if (rb::NowSec() - started > 300) {
        time_limit = true;
        break;
      }
      bool valid = true;
      for (auto& i : rb::net::Validate(s, ctx)) valid = valid && i.severity != rb::net::Issue::Error;
      if (!valid) {
        results.push_back({{"id", s.id}, {"name", s.name}, {"skipped", "не прошла проверку"}});
        continue;
      }
      json r = Helper({{"cmd", "start"}, {"args", s.args}, {"max_seconds", 60}}, true);
      if (!r.value("ok", false)) {
        error = r.value("error", "ошибка помощника");
        history_->Append({rb::NowSec(), s.id, s.name, rb::net::Record::Action::Failed, 0, error});
        results.push_back({{"id", s.id}, {"name", s.name}, {"error", error}});
        if (r.value("noHelper", false)) break;  // nothing can be evaluated without the helper
        continue;
      }
      Sleep(2500);
      auto samples = probe();
      double score = rb::net::ScoreStrategy(samples);
      history_->Append({rb::NowSec(), s.id, s.name, rb::net::Record::Action::Evaluated, score, ""});
      json sj = json::array();
      for (auto& e : samples) sj.push_back({{"target", e.target}, {"ok", e.ok}, {"ms", e.ms}});
      results.push_back({{"id", s.id}, {"name", s.name}, {"score", score}, {"samples", sj}});
      PostUI([results] { Core::Get()->Emit("net.eval", {{"results", results}, {"done", false}}); });
      if (score > best_score) {
        best_score = score;
        best_id = s.id;
      }
      Helper({{"cmd", "stop"}}, false);
    }
    Helper({{"cmd", "stop"}}, false);  // nothing of the evaluation keeps running, whatever path left the loop
    json after = to_json(probe());      // network state once every candidate is stopped
    PostUI([this, results, best_id, best_score, baseline, previous, error, after, time_limit, to_json] {
      evaluating_ = false;
      json out = {{"results", results}, {"done", true}, {"best", best_id}, {"bestScore", best_score}, {"error", error},
                  {"baseline", to_json(baseline)}, {"baselineScore", rb::net::ScoreStrategy(baseline)}, {"after", after}, {"timeLimit", time_limit}};
      bool want_dpi = state_.mode == NetMode::Dpi;
      double base_score = rb::net::ScoreStrategy(baseline);
      const rb::net::Strategy* best = best_id.empty() ? nullptr : FindStrategy(best_id);
      std::string err;
      // Switch only to a candidate that reached something and beats what is active now: on a tie the
      // current strategy stays (where nothing works, every score is ~0 and any candidate would "win").
      if (want_dpi && best && best_score > 0 && (best_score > base_score || previous.empty()) && !rb::net::ShouldRollback(best_score, base_score)) {
        if (StartDpi(*best, &err)) {
          dpi_running_ = true;
          dpi_strategy_ = best->id;
          Core::Get()->settings().Set("net.active_strategy", best->id);
          history_->Append({rb::NowSec(), best->id, best->name, rb::net::Record::Action::Applied, best_score, "выбрана автоматической оценкой"});
          out["applied"] = best->id;
        }
      } else if (want_dpi && !previous.empty()) {
        // the candidates were not better than what worked before: go back to it
        if (auto* prev = FindStrategy(previous); prev && StartDpi(*prev, &err)) {
          dpi_running_ = true;
          history_->Append({rb::NowSec(), prev->id, prev->name, rb::net::Record::Action::RolledBack, base_score, "кандидаты хуже текущей"});
          out["rolledBack"] = prev->id;
        }
      }
      if (!err.empty()) out["error"] = err;
      if (want_dpi && !out.contains("applied") && !out.contains("rolledBack")) {
        // Nothing was started again: say so instead of showing a DPI mode that is not running.
        dpi_running_ = false;
        dpi_strategy_.clear();
        state_.mode = NetMode::Direct;
        state_.active_id.clear();
        Core::Get()->settings().Set("net.mode", "direct");
        SetStatus("direct", "DPI-режим выключен: после оценки ни одна стратегия не запущена");
      }
      last_eval_ = out;
      Core::Get()->Emit("net.eval", out);
      Core::Get()->Emit("net", StateJson());
    });
  });
}

// ---------------------------------------------------------------- mode
bool NetController::SetMode(const std::string& mode, std::string* err, json* steps) {
  rb::net::ModeRequest req;
  req.mode = mode == "proxy" ? NetMode::Proxy : mode == "dpi" ? NetMode::Dpi : NetMode::Direct;
  req.dns = state_.dns;
  auto& settings = Core::Get()->settings();
  if (req.mode == NetMode::Proxy)
    if (auto* r = FindProfile(settings.Get<std::string>("net.active_profile"))) req.proxy = r->p;
  if (req.mode == NetMode::Dpi) {
    if (auto* s = FindStrategy(settings.Get<std::string>("net.active_strategy"))) req.strategy = *s;
    req.strategy_context = ZapretContext();
  }
  rb::net::ModeDecision d = rb::net::Plan(state_, req);
  *steps = d.steps;
  if (!d.allowed) {
    *err = d.reason;
    return false;
  }
  // Leave the old mode completely before entering the new one: never two at once.
  NetMode old = state_.mode;
  if (old == NetMode::Proxy) StopProxy();
  if (old == NetMode::Dpi) StopDpi();
  state_.mode = req.mode;
  state_.active_id.clear();
  restart_attempts_ = 0;
  bool ok = true;
  if (req.mode == NetMode::Proxy) {
    if (!socks_port_) socks_port_ = FreeLoopbackPort();
    ApplyAll();  // proxy pref first: from this moment nothing goes out directly
    ok = StartProxy(err);
    if (!ok) SetStatus("down", *err);
  } else if (req.mode == NetMode::Dpi) {
    ApplyAll();
    ok = StartDpi(*req.strategy, err);
    dpi_running_ = ok;
    dpi_strategy_ = ok ? req.strategy->id : "";
    if (ok) {
      state_.active_id = req.strategy->id;
      history_->Append({rb::NowSec(), req.strategy->id, req.strategy->name, rb::net::Record::Action::Applied, 0, "включена вручную"});
      SetStatus("up", req.strategy->name);
      DpiSafetyCheck();
    } else {
      // DPI could not start: this is plain direct traffic, and it is reported as exactly that.
      history_->Append({rb::NowSec(), req.strategy->id, req.strategy->name, rb::net::Record::Action::Failed, 0, *err});
      state_.mode = NetMode::Direct;
      SetStatus("direct", "DPI-режим не включён: " + *err);
    }
  } else {
    ApplyAll();
    SetStatus("direct", "");
  }
  settings.Set("net.mode", ModeName(state_.mode));
  Core::Get()->Emit("net", StateJson());
  return ok;
}

void NetController::Start() {
  thread_ = CefThread::CreateThread("rb-net");
  runner_ = thread_->GetTaskRunner();
  Load();
  running_ = true;
  auto& s = Core::Get()->settings();
  std::string mode = s.Get<std::string>("net.mode");
  std::string err;
  json steps;
  ApplyDns();
  if (mode == "proxy") {
    // Decide before any tab exists: if the profile is gone the mode stays Proxy and fails closed.
    state_.mode = NetMode::Proxy;
    socks_port_ = FreeLoopbackPort();
    http_port_ = FreeLoopbackPort();
    ApplyAll();
    if (!StartProxy(&err)) SetStatus("down", err);
  } else if (mode == "dpi") {
    ApplyAll();
    const rb::net::Strategy* st = FindStrategy(s.Get<std::string>("net.active_strategy"));
    if (st) {
      rb::net::Strategy copy = *st;
      // connecting to the helper blocks, keep it off the UI thread
      PostNet([this, copy] {
        json r = Helper({{"cmd", "start"}, {"args", copy.args}}, false);
        PostUI([this, r, copy] {
          if (r.value("ok", false)) {
            state_.mode = NetMode::Dpi;
            state_.active_id = dpi_strategy_ = copy.id;
            dpi_running_ = true;
            SetStatus("up", copy.name);
            DpiSafetyCheck();
          } else {
            SetStatus("direct", "DPI-режим не включён: " + r.value("error", ""));
          }
        });
      });
    } else {
      SetStatus("direct", "DPI-режим не включён: стратегия не выбрана");
    }
  } else {
    ApplyAll();
  }
  s.Subscribe("net.dns.", [this](std::string_view, const json&) {
    PostUI([this] {
      ApplyDns();
      Core::Get()->Emit("net", StateJson());
    });
  });
  if (s.Get<std::string>("net.dns.mode") == "doh" && s.Get<std::string>("net.dns.provider") == "auto") RankDns(nullptr);
  RegisterIpc();
  PostUIDelayed([this] { MonitorTick(); }, 30000);
}

void NetController::BeginShutdown() {
  shutting_down_ = true;
  running_ = false;
}

void NetController::Stop() {
  shutting_down_ = true;
  StopProxy();
  if (thread_) thread_->Stop();
  runner_ = nullptr;
  thread_ = nullptr;
  // The helper notices the browser exit on its own and stops winws2; ask politely as well.
  if (helper_pipe_ != INVALID_HANDLE_VALUE) {
    Helper({{"cmd", "stop"}}, false);
    CloseHandle(helper_pipe_);
    helper_pipe_ = INVALID_HANDLE_VALUE;
  }
}

// Health check of the active path only (no probes at all in Direct mode: no background traffic).
void NetController::MonitorTick() {
  if (!running_) return;
  PostUIDelayed([this] { MonitorTick(); }, 30000);
  if (state_.mode == NetMode::Direct || evaluating_) return;
  auto targets = rb::Split(Core::Get()->settings().Get<std::string>("net.probe_targets"), ',');
  if (targets.empty()) return;
  bool proxy = state_.mode == NetMode::Proxy;
  if (proxy && !xray_.process) return;
  std::string via = proxy ? "127.0.0.1:" + std::to_string(http_port_) : "";
  std::string target = rb::Trim(targets[0]), id = state_.active_id;
  int gen = xray_generation_;
  PostNet([this, via, target, id, gen, proxy] {
    auto r = rb::net::HttpProbe(target, via, 8000, 64 * 1024);
    PostUI([this, r, id, gen, proxy] {
      if (proxy && gen != xray_generation_) return;
      if (auto* rec = FindProfile(id)) {
        rb::net::Update(rec->stats, r, rb::NowSec());
        Save();
      }
      monitor_failures_ = r.ok ? 0 : monitor_failures_ + 1;
      if (r.ok && status_ == "degraded") SetStatus("up", "");
      if (monitor_failures_ == 3) {
        SetStatus("degraded", "три проверки подряд без ответа: " + r.error);
        if (!proxy && dpi_running_) DpiSafetyCheck();
        if (proxy && Core::Get()->settings().Get<bool>("net.auto_recover")) {
          std::string err;
          StartProxy(&err);  // connection recovery: restart the same profile
        }
      }
    });
  });
}

json NetController::ProfileJson(const ProfileRec& r) {
  static const char* proto[] = {"vless", "shadowsocks", "socks5", "http"};
  return {{"id", r.p.id}, {"name", r.p.name}, {"protocol", proto[static_cast<int>(r.p.protocol)]}, {"address", r.p.address}, {"port", r.p.port},
          {"source", r.p.source}, {"summary", rb::net::Redacted(r.p)}, {"score", rb::net::Score(r.stats)},
          {"transport", r.p.params.count("type") ? r.p.params.at("type") : ""}, {"security", r.p.params.count("security") ? r.p.params.at("security") : ""},
          {"stats", rb::net::ToJson(r.stats)}};
}

json NetController::StateJson() {
  auto& s = Core::Get()->settings();
  rb::net::NetQuality q = Core::Get()->cache()->meter().Snapshot();
  json rank = json::array();
  for (auto& r : dns_rank_) rank.push_back({{"id", r.provider_id}, {"reachable", r.reachable}, {"ms", r.ewma_ms}, {"success", r.success_rate}});
  return {{"mode", ModeName(state_.mode)}, {"status", status_}, {"message", message_},
          {"activeProfile", s.Get<std::string>("net.active_profile")}, {"activeStrategy", s.Get<std::string>("net.active_strategy")},
          {"xrayRunning", xray_.process != nullptr}, {"socksPort", socks_port_}, {"httpPort", http_port_},
          {"dpiRunning", dpi_running_}, {"evaluating", evaluating_}, {"helperConnected", helper_pipe_ != INVALID_HANDLE_VALUE},
          // What was actually verified, per mode; shown next to every network control in the UI.
          {"verify", {{"direct", "проверено"},
                      {"proxy", "проверено на локальном апстриме; VLESS/REALITY с настоящим сервером не проверялись"},
                      {"dpi", "не проверено: живой тест пройден частично, против настоящей DPI-блокировки не проверялось"}}},
          {"dns", {{"mode", s.Get<std::string>("net.dns.mode")}, {"provider", s.Get<std::string>("net.dns.provider")}, {"label", dns_label_},
                   {"template", dns_template_}, {"rank", rank}}},
          {"quality", {{"throughputKbps", q.throughput_kbps}, {"rttMs", q.rtt_ms}, {"lossPct", q.loss_pct}}},
          {"autoRecover", s.Get<bool>("net.auto_recover")},
          {"notes", {{"proxy", "Прокси (Xray): через сервер идёт только трафик этого браузера. Это не VPN: остальные программы не затронуты."},
                     {"dpi", "Обход DPI (winws2): трафик идёт напрямую к сайтам, меняется только форма первых пакетов. Адрес не скрывается, шифрования не добавляет. Действует на всю систему, пока включён."},
                     {"dns", "DNS: выбирает, кто отвечает на запросы имён. В режиме прокси имена сайтов разрешает прокси-сервер, DoH при этом для них не используется."},
                     {"vpn", "VPN в браузер не встроен. Системный VPN работает независимо и здесь не управляется."}}}};
}

void NetController::AddProfiles(std::vector<rb::net::ProxyProfile> list, int* added) {
  for (auto& p : list) {
    bool dup = false;
    for (auto& r : profiles_)
      dup = dup || (r.p.address == p.address && r.p.port == p.port && r.p.user == p.user && r.p.protocol == p.protocol);
    if (dup) continue;
    if (p.name.empty()) p.name = p.address + ":" + std::to_string(p.port);
    profiles_.push_back({std::move(p), {}});
    ++*added;
  }
}

void NetController::FetchSubscription(const std::string& url, std::function<void(bool, std::string)> done) {
  FetchText(url, std::move(done));
}

void FetchText(const std::string& url, std::function<void(bool, std::string)> done) {
  CefRefPtr<CefRequest> req = CefRequest::Create();
  req->SetURL(url);
  req->SetMethod("GET");
  req->SetFlags(UR_FLAG_DISABLE_CACHE);  // no cookies, no cache
  CefURLRequest::Create(req, new BodyClient(std::move(done)), Core::Get()->context(false));
}

void NetController::RegisterIpc() {
  Ipc* ipc = Core::Get()->ipc();
  auto& settings = Core::Get()->settings();

  ipc->On("net.state", [this](const Call& c) { c.Ok(StateJson()); });
  ipc->On("net.setMode", [this](const Call& c) {
    if (evaluating_) return c.Fail("идёт оценка стратегий");
    std::string err;
    json steps;
    bool ok = SetMode(c.args.value("mode", "direct"), &err, &steps);
    if (!ok) return c.Fail(err);
    c.Ok({{"steps", steps}, {"state", StateJson()}});
  });

  // ---- proxy profiles
  ipc->On("net.profiles.list", [this](const Call& c) {
    json a = json::array();
    for (auto& r : profiles_) a.push_back(ProfileJson(r));
    c.Ok({{"items", a}, {"subscriptions", subscriptions_}});
  });
  ipc->On("net.profiles.add", [this](const Call& c) {
    // Accepts a URI, several URIs, a base64 subscription body, or Xray JSON.
    std::string text = rb::Trim(c.args.value("text", ""));
    if (text.empty()) return c.Fail("пустой ввод");
    std::vector<rb::net::ProxyProfile> list;
    std::string err;
    int skipped = 0;
    if (text[0] == '{' || text[0] == '[') {
      list = rb::net::ParseXrayJson(text, &err);
    } else {
      auto sub = rb::net::ParseSubscription(text, "");
      list = sub.profiles;
      skipped = sub.skipped;
      if (!sub.errors.empty()) err = sub.errors[0];
      for (auto& p : list) p.source = "uri";
    }
    if (list.empty()) return c.Fail(err.empty() ? "не найдено ни одного поддерживаемого профиля" : err);
    int added = 0;
    AddProfiles(std::move(list), &added);
    Save();
    c.Ok({{"added", added}, {"skipped", skipped}, {"warning", err}});
  });
  ipc->On("net.profiles.remove", [this, &settings](const Call& c) {
    std::string id = c.args.value("id", "");
    if (state_.mode == NetMode::Proxy && settings.Get<std::string>("net.active_profile") == id) return c.Fail("профиль сейчас используется");
    profiles_.erase(std::remove_if(profiles_.begin(), profiles_.end(), [&](auto& r) { return r.p.id == id; }), profiles_.end());
    Save();
    c.Ok();
  });
  ipc->On("net.profiles.rename", [this](const Call& c) {
    auto* r = FindProfile(c.args.value("id", ""));
    if (!r) return c.Fail("нет такого профиля");
    r->p.name = c.args.value("name", r->p.name);
    Save();
    c.Ok();
  });
  ipc->On("net.profiles.activate", [this, &settings](const Call& c) {
    std::string id = c.args.value("id", "");
    if (!FindProfile(id)) return c.Fail("нет такого профиля");
    settings.Set("net.active_profile", id);
    std::string err;
    if (state_.mode == NetMode::Proxy && !StartProxy(&err)) {  // switch server inside the same mode
      SetStatus("down", err);
      return c.Fail(err);
    }
    c.Ok(StateJson());
  });
  ipc->On("net.profiles.uri", [this](const Call& c) {
    auto* r = FindProfile(c.args.value("id", ""));
    if (!r) return c.Fail("нет такого профиля");
    c.Ok({{"uri", rb::net::ToUri(r->p)}});  // explicit user action: the URI contains the secret
  });
  // Local scoring: every profile gets its own short-lived xray on private ports.
  ipc->On("net.profiles.test", [this](const Call& c) {
    std::string only = c.args.value("id", "");
    std::vector<rb::net::ProxyProfile> list;
    for (auto& r : profiles_) if (only.empty() || r.p.id == only) list.push_back(r.p);
    if (list.empty()) return c.Fail("нет профилей");
    std::string target = rb::Trim(rb::Split(Core::Get()->settings().Get<std::string>("net.probe_targets"), ',').front());
    auto log = GetPaths().profile_dir / "logs" / "xray-test.log";
    PostNet([this, c, list, target, log] {
      json results = json::array();
      for (auto& p : list) {
        Child ch;
        std::string err;
        int socks = FreeLoopbackPort(), http = FreeLoopbackPort();
        rb::net::HttpProbeResult best;
        best.error = "не запущен";
        if (SpawnXray(p, socks, http, log, &ch, &err)) {
          bool up = false;
          for (int i = 0; i < 40 && !up; ++i) {
            up = PortOpen(http, 200);
            if (!up) Sleep(100);
          }
          if (up) {
            for (int i = 0; i < 3; ++i) {
              auto r = rb::net::HttpProbe(target, "127.0.0.1:" + std::to_string(http), 8000, 256 * 1024);
              std::string id = p.id;
              PostUI([this, id, r] {
                if (auto* rec = FindProfile(id)) rb::net::Update(rec->stats, r, rb::NowSec());
              });
              if (i == 0 || (r.ok && (!best.ok || r.ttfb_ms < best.ttfb_ms))) best = r;
            }
          } else {
            best.error = "xray не открыл порт";
          }
          TerminateProcess(ch.process, 0);
          CloseHandle(ch.process);
          CloseHandle(ch.job);
        } else {
          best.error = err;
        }
        results.push_back({{"id", p.id}, {"ok", best.ok}, {"status", best.status}, {"ttfbMs", best.ttfb_ms}, {"kbps", best.kbps}, {"error", best.error}});
      }
      PostUI([this, c, results] {
        Save();
        json a = json::array();
        for (auto& r : profiles_) a.push_back(ProfileJson(r));
        c.Ok({{"results", results}, {"items", a}});
      });
    });
  });

  // ---- subscriptions
  ipc->On("net.subs.update", [this](const Call& c) {
    std::string url = rb::Trim(c.args.value("url", ""));
    if (!rb::StartsWith(url, "https://")) return c.Fail("подписка должна быть по https://");
    FetchSubscription(url, [this, c, url](bool ok, std::string body) {
      if (!ok) return c.Fail("не удалось загрузить подписку (в текущем сетевом режиме)");
      auto sub = rb::net::ParseSubscription(body, url);
      if (sub.profiles.empty()) return c.Fail("в подписке нет поддерживаемых профилей");
      std::string active = Core::Get()->settings().Get<std::string>("net.active_profile");
      std::string tag = "subscription:" + url;
      // replace the previous content of this subscription, keep the one in use
      profiles_.erase(std::remove_if(profiles_.begin(), profiles_.end(), [&](auto& r) { return r.p.source == tag && r.p.id != active; }), profiles_.end());
      int added = 0;
      AddProfiles(sub.profiles, &added);
      if (std::find(subscriptions_.begin(), subscriptions_.end(), url) == subscriptions_.end()) subscriptions_.push_back(url);
      Save();
      c.Ok({{"added", added}, {"skipped", sub.skipped}, {"errors", sub.errors.size()}});
    });
  });
  ipc->On("net.subs.remove", [this](const Call& c) {
    std::string url = c.args.value("url", "");
    subscriptions_.erase(std::remove(subscriptions_.begin(), subscriptions_.end(), url), subscriptions_.end());
    Save();
    c.Ok();
  });

  // ---- DNS
  ipc->On("net.dns.list", [this](const Call& c) {
    json a = json::array();
    for (auto& p : providers_)
      a.push_back({{"id", p.id}, {"name", p.name}, {"doh", p.doh_template}, {"dot", p.dot_host}, {"needsId", p.needs_config_id}, {"notes", p.notes}});
    c.Ok({{"items", a}, {"state", StateJson()["dns"]},
          {"dotNote", "DoT в Chromium не реализован: адреса DoT показаны для справки и проверки доступности, применить можно только DoH."}});
  });
  ipc->On("net.dns.rank", [this](const Call& c) { RankDns([this, c] { c.Ok(StateJson()["dns"]); }); });
  ipc->On("net.dns.probeDot", [this](const Call& c) {
    std::string host = c.args.value("host", "");
    std::string err;
    if (!rb::net::ValidateDotHost(host, &err)) return c.Fail(err);
    if (state_.mode == NetMode::Proxy) return c.Fail("в режиме прокси прямые проверки не выполняются");
    PostNet([c, host] {
      double ms = 0;
      bool ok = TcpReachable(host, 853, 4000, &ms);
      c.Ok({{"ok", ok}, {"ms", ms}});
    });
  });

  // ---- diagnostics
  ipc->On("net.diag", [this](const Call& c) {
    auto targets = rb::Split(Core::Get()->settings().Get<std::string>("net.probe_targets"), ',');
    bool proxy = state_.mode == NetMode::Proxy;
    if (proxy && !xray_.process) return c.Ok({{"results", json::array()}, {"note", "прокси не запущен: в этом режиме прямые проверки не делаются"}});
    std::string via = proxy ? "127.0.0.1:" + std::to_string(http_port_) : "";
    std::string doh = dns_template_;
    PostNet([this, c, targets, via, proxy, doh] {
      json results = json::array();
      for (auto& t : targets) {
        auto r = rb::net::HttpProbe(rb::Trim(t), via, 8000, 256 * 1024);
        results.push_back({{"kind", "http"}, {"target", rb::Trim(t)}, {"ok", r.ok}, {"status", r.status}, {"connectMs", r.connect_ms},
                           {"ttfbMs", r.ttfb_ms}, {"totalMs", r.total_ms}, {"kbps", r.kbps}, {"error", r.error}});
      }
      if (!doh.empty()) {
        auto d = rb::net::ProbeDoh(doh, "example.com", 5000, via);
        results.push_back({{"kind", "doh"}, {"target", doh}, {"ok", d.ok}, {"status", d.http_status}, {"ttfbMs", d.ms}, {"error", d.error}});
      }
      if (!proxy && !targets.empty()) {
        // ICMP only outside proxy mode (it cannot go through the proxy)
        auto p = rb::net::Ping(rb::UrlHost(rb::Trim(targets[0])), 4, 1500);
        Core::Get()->cache()->meter().AddPing(p);
        results.push_back({{"kind", "ping"}, {"target", rb::UrlHost(rb::Trim(targets[0]))}, {"ok", p.received > 0}, {"lossPct", p.loss_pct}, {"ttfbMs", p.avg_ms}});
      }
      PostUI([this, c, results] {
        last_diag_ = results;
        c.Ok({{"results", results}, {"state", StateJson()}});
      });
    });
  });
  ipc->On("net.log", [](const Call& c) {
    auto text = rb::ReadFile(GetPaths().profile_dir / "logs" / "xray.log");
    std::string t = text ? *text : "";
    if (t.size() > 16000) t = t.substr(t.size() - 16000);
    c.Ok({{"xray", t}});
  });

  // ---- zapret2 strategies
  ipc->On("net.zapret.list", [this](const Call& c) {
    auto ctx = ZapretContext();
    json lib = json::array(), user = json::array(), hist = json::array();
    for (auto& s : library_) lib.push_back(StrategyJson(s, rb::net::Validate(s, ctx)));
    for (auto& s : user_strategies_) user.push_back(StrategyJson(s, rb::net::Validate(s, ctx)));
    static const char* act[] = {"applied", "rolled_back", "evaluated", "failed"};
    for (auto& r : history_->Last(40))
      hist.push_back({{"ts", r.ts}, {"id", r.strategy_id}, {"name", r.name}, {"action", act[static_cast<int>(r.action)]}, {"score", r.score}, {"detail", r.detail}});
    bool binaries = HashIs(ctx.working_directory / "winws2.exe", rb::net::pins::kWinws2Exe);
    c.Ok({{"library", lib}, {"user", user}, {"history", hist}, {"binariesOk", binaries},
          {"targets", Core::Get()->settings().Get<std::string>("net.dpi_targets")}});
  });
  ipc->On("net.zapret.validate", [this](const Call& c) {
    rb::net::Strategy s;
    s.name = c.args.value("name", "");
    s.args = c.args.value("args", std::vector<std::string>{});
    c.Ok(StrategyJson(s, rb::net::Validate(s, ZapretContext())));
  });
  ipc->On("net.zapret.save", [this](const Call& c) {
    rb::net::Strategy s;
    s.id = c.args.value("id", "");
    s.name = rb::Trim(c.args.value("name", ""));
    s.args = c.args.value("args", std::vector<std::string>{});
    s.notes = c.args.value("notes", "");
    if (s.name.empty()) return c.Fail("нужно имя стратегии");
    for (auto& i : rb::net::Validate(s, ZapretContext()))
      if (i.severity == rb::net::Issue::Error) return c.Fail("стратегия не прошла проверку: " + i.message);
    s.source = "user";
    for (auto& u : user_strategies_)
      if (!s.id.empty() && u.id == s.id) {
        s.created = u.created;
        u = s;
        Save();
        return c.Ok({{"id", s.id}});
      }
    s.id = "user-" + std::to_string(rb::NowMs());
    s.created = rb::NowSec();
    user_strategies_.push_back(s);
    Save();
    c.Ok({{"id", s.id}});
  });
  ipc->On("net.zapret.remove", [this](const Call& c) {
    std::string id = c.args.value("id", "");
    if (dpi_running_ && dpi_strategy_ == id) return c.Fail("стратегия сейчас используется");
    user_strategies_.erase(std::remove_if(user_strategies_.begin(), user_strategies_.end(), [&](auto& s) { return s.id == id; }), user_strategies_.end());
    Save();
    c.Ok();
  });
  ipc->On("net.zapret.export", [this](const Call& c) {
    std::vector<rb::net::Strategy> list;
    for (auto& id : c.args.value("ids", std::vector<std::string>{})) if (auto* s = FindStrategy(id)) list.push_back(*s);
    if (list.empty()) list = user_strategies_;
    c.Ok({{"json", rb::net::ExportJson(list)}});
  });
  ipc->On("net.zapret.import", [this](const Call& c) {
    std::string err;
    auto list = rb::net::ImportJson(c.args.value("json", ""), &err);
    if (list.empty()) return c.Fail(err.empty() ? "нет стратегий" : err);
    int added = 0, rejected = 0;
    for (auto& s : list) {
      bool valid = true;
      for (auto& i : rb::net::Validate(s, ZapretContext())) valid = valid && i.severity != rb::net::Issue::Error;
      if (!valid) { ++rejected; continue; }
      user_strategies_.push_back(s);
      ++added;
    }
    Save();
    c.Ok({{"added", added}, {"rejected", rejected}});
  });
  ipc->On("net.zapret.select", [this, &settings](const Call& c) {
    std::string id = c.args.value("id", "");
    if (!FindStrategy(id)) return c.Fail("нет такой стратегии");
    settings.Set("net.active_strategy", id);
    c.Ok();
  });
  ipc->On("net.zapret.evaluate", [this](const Call& c) {
    if (evaluating_) return c.Fail("оценка уже идёт");
    if (state_.mode == NetMode::Proxy) return c.Fail("сначала выключите режим прокси: два режима одновременно не работают");
    Evaluate(c.args.value("ids", std::vector<std::string>{}));
    c.Ok({{"started", true}});
  });
  ipc->On("net.zapret.lastEval", [this](const Call& c) { c.Ok(last_eval_.is_null() ? json::object() : last_eval_); });
  ipc->On("net.helper.status", [this](const Call& c) {
    PostNet([this, c] { c.Ok(Helper({{"cmd", "status"}}, false)); });
  });
}

}  // namespace rbapp
