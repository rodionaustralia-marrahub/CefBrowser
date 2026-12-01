// rb_netsvc.exe — the only privileged piece of CefBrowser.
// A tiny supervisor for winws2 (zapret2). It runs elevated, the browser never does. It accepts
// exactly three commands over a named pipe from the one browser process that it was started for,
// and starts exactly one pinned binary with arguments that pass the strategy validator.
// It installs nothing: no service, no autostart. WinDivert loads its (signed) driver while winws2
// runs and unloads it when winws2 exits. The helper exits as soon as the browser exits.
#include <windows.h>
#include <sddl.h>
#include <shlobj.h>
#include <softpub.h>
#include <wintrust.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>

#include "common/util.h"
#include "json.hpp"
#include "net/pins.h"
#include "net/zapret.h"

using json = nlohmann::json;
namespace fs = std::filesystem;

#pragma comment(lib, "wintrust")
#pragma comment(lib, "version")

namespace {

bool g_driver_foreign = false;  // WinDivert was already loaded when the helper started: someone else's, never unload
std::atomic<int> g_generation{0};

// Authenticode chain of the kernel driver. No revocation fetch (must work offline); the SHA-256
// pin checked next to this call is the hard identity check.
bool DriverSigned(const fs::path& f) {
  WINTRUST_FILE_INFO fi{sizeof fi, f.c_str()};
  WINTRUST_DATA d{sizeof d};
  d.dwUIChoice = WTD_UI_NONE;
  d.fdwRevocationChecks = WTD_REVOKE_NONE;
  d.dwUnionChoice = WTD_CHOICE_FILE;
  d.pFile = &fi;
  d.dwStateAction = WTD_STATEACTION_VERIFY;
  d.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;
  GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
  LONG r = WinVerifyTrust(nullptr, &action, &d);
  d.dwStateAction = WTD_STATEACTION_CLOSE;
  WinVerifyTrust(nullptr, &action, &d);
  return r == ERROR_SUCCESS;
}

std::string FileVersion(const fs::path& f) {
  DWORD h = 0, n = GetFileVersionInfoSizeW(f.c_str(), &h);
  std::string buf(n, '\0');
  // The string field, as Explorer shows it: WinDivert 2.2.x carries "2.2" there while its binary
  // VS_FIXEDFILEINFO says 2.0.0.
  WORD* tr = nullptr;
  wchar_t* text = nullptr;
  UINT len = 0;
  if (!n || !GetFileVersionInfoW(f.c_str(), 0, n, buf.data()) ||
      !VerQueryValueW(buf.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&tr), &len) || len < 4) return "";
  wchar_t key[64];
  swprintf_s(key, L"\\StringFileInfo\\%04x%04x\\FileVersion", tr[0], tr[1]);
  if (!VerQueryValueW(buf.data(), key, reinterpret_cast<void**>(&text), &len) || !len) return "";
  return rb::WideToUtf8(text);
}

// State of the WinDivert driver service: SERVICE_RUNNING etc., 0 when it is not installed.
DWORD DriverControl(bool stop) {
  DWORD state = 0;
  if (SC_HANDLE m = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)) {
    if (SC_HANDLE s = OpenServiceW(m, L"WinDivert", SERVICE_QUERY_STATUS | (stop ? SERVICE_STOP : 0))) {
      SERVICE_STATUS st{};
      if (stop ? ControlService(s, SERVICE_CONTROL_STOP, &st) : QueryServiceStatus(s, &st)) state = st.dwCurrentState;
      else if (QueryServiceStatus(s, &st)) state = st.dwCurrentState;
      CloseServiceHandle(s);
    }
    CloseServiceHandle(m);
  }
  return state;
}

const char* DriverStateName() {
  switch (DriverControl(false)) {
    case 0: return "absent";
    case SERVICE_RUNNING: return "running";
    case SERVICE_STOPPED: return "stopped";
    case SERVICE_STOP_PENDING: return "stopping";
    default: return "other";
  }
}

fs::path g_dir;       // <app>\bin\flowseal\bin
fs::path g_root;      // <app>\bin\flowseal
HANDLE g_child = nullptr, g_job = nullptr;
DWORD g_child_pid = 0;
std::mutex g_mu;
std::string g_log;    // last output of winws2, memory only

bool Elevated() {
  HANDLE tok = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
  TOKEN_ELEVATION e{};
  DWORD len = 0;
  bool ok = GetTokenInformation(tok, TokenElevation, &e, sizeof e, &len) && e.TokenIsElevated;
  CloseHandle(tok);
  return ok && IsUserAnAdmin();
}

bool HashIs(const fs::path& f, const char* pin) {
  auto h = rb::Sha256File(f);
  return h && *h == pin;
}

void StopChild() {
  std::lock_guard lk(g_mu);
  if (g_child) {
    TerminateProcess(g_child, 0);
    WaitForSingleObject(g_child, 3000);
    CloseHandle(g_child);
    g_child = nullptr;
    g_child_pid = 0;
  }
  if (g_job) {
    CloseHandle(g_job);
    g_job = nullptr;
  }
  // winws2 is gone, its WinDivert handle is closed: unload the driver unless it was someone else's.
  // shortcut: "foreign" is decided once at helper start; an app that loads WinDivert later gets a
  // stop request too (it unloads when that app closes its handle). Upgrade if that ever matters.
  if (!g_driver_foreign) DriverControl(true);
}

bool ChildRunning() {
  std::lock_guard lk(g_mu);
  return g_child && WaitForSingleObject(g_child, 0) == WAIT_TIMEOUT;
}

// Every path an argument mentions must stay inside the bundled zapret directory.
bool PathsConfined(const std::vector<std::string>& args, std::string* why) {
  std::wstring root = rb::Utf8ToWide(rb::ToLower(rb::WideToUtf8(fs::weakly_canonical(g_root).wstring())));
  for (auto& a : args) {
    if (a.find("..") != std::string::npos) {
      *why = "path traversal in argument: " + a;
      return false;
    }
    auto eq = a.find('=');
    if (eq == std::string::npos) continue;
    std::string v = a.substr(eq + 1);
    if (auto at = v.find('@'); at != std::string::npos) v = v.substr(at + 1);
    if (!v.empty() && v.front() == '"') v = v.substr(1, v.find('"', 1) == std::string::npos ? std::string::npos : v.find('"', 1) - 1);
    bool absolute = v.size() > 2 && (v[1] == ':' || v.rfind("\\\\", 0) == 0);
    if (!absolute) continue;
    std::error_code ec;
    std::wstring canon = rb::Utf8ToWide(rb::ToLower(rb::WideToUtf8(fs::weakly_canonical(rb::Utf8ToWide(v), ec).wstring())));
    if (ec || canon.rfind(root, 0) != 0) {
      *why = "file outside the bundled zapret directory: " + v;
      return false;
    }
  }
  return true;
}

json Start(const json& req) {
  if (!Elevated()) return {{"ok", false}, {"error", "помощник запущен без прав администратора: WinDivert недоступен"}};
  std::vector<std::string> args = req.value("args", std::vector<std::string>{});
  struct Pin { const wchar_t* name; const char* hash; };
  const Pin pins[] = {{L"winws2.exe", rb::net::pins::kWinws2Exe}, {L"WinDivert.dll", rb::net::pins::kWinDivertDll},
                      {L"WinDivert64.sys", rb::net::pins::kWinDivertSys}, {L"cygwin1.dll", rb::net::pins::kCygwinDll}};
  for (auto& p : pins)
    if (!HashIs(g_dir / p.name, p.hash)) return {{"ok", false}, {"error", "файл не совпадает с закреплённым хешем: " + rb::WideToUtf8(p.name)}};
  if (!DriverSigned(g_dir / "WinDivert64.sys")) return {{"ok", false}, {"error", "цифровая подпись драйвера WinDivert64.sys не прошла проверку"}};
  if (std::string v = FileVersion(g_dir / "WinDivert64.sys"); v != "2.2" && v.rfind("2.2.", 0) != 0)
    return {{"ok", false}, {"error", "неожиданная версия драйвера WinDivert: " + v}};
  rb::net::Strategy s;
  s.args = args;
  rb::net::ValidateContext ctx;
  ctx.check_files = true;
  ctx.working_directory = g_dir;
  for (auto& i : rb::net::Validate(s, ctx))
    if (i.severity == rb::net::Issue::Error) return {{"ok", false}, {"error", "стратегия отклонена: " + i.message}};
  std::string why;
  if (!PathsConfined(args, &why)) return {{"ok", false}, {"error", why}};

  StopChild();
  SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
  HANDLE out_r = nullptr, out_w = nullptr;
  CreatePipe(&out_r, &out_w, &sa, 0);
  SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
  std::wstring cmd = rb::Utf8ToWide(rb::net::ToCommandLine(s, rb::WideToUtf8((g_dir / "winws2.exe").wstring())));
  STARTUPINFOW si{sizeof si};
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdOutput = si.hStdError = out_w;
  PROCESS_INFORMATION pi{};
  BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, g_dir.c_str(), &si, &pi);
  CloseHandle(out_w);
  if (!ok) {
    CloseHandle(out_r);
    return {{"ok", false}, {"error", "не удалось запустить winws2 (" + std::to_string(GetLastError()) + ")"}};
  }
  {
    std::lock_guard lk(g_mu);
    g_log.clear();
    g_job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION jl{};
    jl.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(g_job, JobObjectExtendedLimitInformation, &jl, sizeof jl);
    AssignProcessToJobObject(g_job, pi.hProcess);
    g_child = pi.hProcess;
    g_child_pid = pi.dwProcessId;
  }
  ResumeThread(pi.hThread);
  CloseHandle(pi.hThread);
  std::thread([out_r] {
    char buf[4096];
    DWORD n = 0;
    while (ReadFile(out_r, buf, sizeof buf, &n, nullptr) && n) {
      std::lock_guard lk(g_mu);
      g_log.append(buf, n);
      if (g_log.size() > 65536) g_log.erase(0, g_log.size() - 65536);
    }
    CloseHandle(out_r);
  }).detach();
  int gen = ++g_generation;
  if (int limit = req.value("max_seconds", 0); limit > 0) {
    // Time-limited run (strategy tests): winws2 is stopped even if the browser never asks.
    std::thread([gen, limit] {
      Sleep(static_cast<DWORD>(std::clamp(limit, 5, 3600)) * 1000);
      if (g_generation == gen) StopChild();
    }).detach();
  }
  Sleep(900);
  if (!ChildRunning()) {
    std::string log;
    {
      std::lock_guard lk(g_mu);
      log = g_log;
    }
    StopChild();
    return {{"ok", false}, {"error", "winws2 завершился сразу после запуска"}, {"log", log}};
  }
  return {{"ok", true}, {"pid", g_child_pid}, {"driver", DriverStateName()}};
}

json Handle(const std::string& text) {
  json req = json::parse(text, nullptr, false);
  if (!req.is_object()) return {{"ok", false}, {"error", "bad request"}};
  std::string cmd = req.value("cmd", "");
  if (cmd == "start") return Start(req);
  if (cmd == "stop") {
    ++g_generation;
    StopChild();
    return {{"ok", true}, {"driver", DriverStateName()}};
  }
  if (cmd == "status") {
    bool running = ChildRunning();
    json driver = {{"state", DriverStateName()}, {"foreign", g_driver_foreign}, {"signed", DriverSigned(g_dir / "WinDivert64.sys")},
                   {"version", FileVersion(g_dir / "WinDivert64.sys")}, {"sha256", rb::Sha256File(g_dir / "WinDivert64.sys").value_or("")}};
    std::lock_guard lk(g_mu);
    return {{"ok", true}, {"running", running}, {"pid", g_child_pid}, {"elevated", Elevated()}, {"log", g_log}, {"version", RB_VERSION}, {"driver", driver}};
  }
  return {{"ok", false}, {"error", "unknown command"}};
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  DWORD parent_pid = 0;
  for (int i = 1; i + 1 < argc; ++i)
    if (!wcscmp(argv[i], L"--parent")) parent_pid = wcstoul(argv[i + 1], nullptr, 10);
  if (!parent_pid) return 2;
  wchar_t self[MAX_PATH * 2];
  GetModuleFileNameW(nullptr, self, _countof(self));
  fs::path app = fs::path(self).parent_path();
  g_root = app / "bin" / "flowseal";
  g_dir = g_root / "bin";
  g_driver_foreign = DriverControl(false) == SERVICE_RUNNING;

  // Serve only the browser that lives next to this helper.
  HANDLE parent = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, parent_pid);
  if (!parent) return 3;
  wchar_t image[MAX_PATH * 2];
  DWORD len = _countof(image);
  if (!QueryFullProcessImageNameW(parent, 0, image, &len) || _wcsicmp(image, (app / "CefBrowser.exe").c_str()) != 0) return 4;

  // Pipe ACL: SYSTEM, Administrators and the browser's user; medium integrity may write, lower may not.
  HANDLE ptok = nullptr;
  std::wstring user_sid;
  if (OpenProcessToken(parent, TOKEN_QUERY, &ptok)) {
    BYTE buf[256];
    DWORD n = 0;
    if (GetTokenInformation(ptok, TokenUser, buf, sizeof buf, &n)) {
      LPWSTR s = nullptr;
      if (ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buf)->User.Sid, &s)) {
        user_sid = s;
        LocalFree(s);
      }
    }
    CloseHandle(ptok);
  }
  if (user_sid.empty()) return 5;
  std::wstring sddl = L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;" + user_sid + L")S:(ML;;NW;;;ME)";
  SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, FALSE};
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sa.lpSecurityDescriptor, nullptr)) return 6;
  std::wstring name = rb::net::pins::kHelperPipePrefix + std::to_wstring(parent_pid);
  HANDLE pipe = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                 PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 262144, 262144, 0, &sa);
  if (pipe == INVALID_HANDLE_VALUE) return 7;

  std::thread([parent] {
    WaitForSingleObject(parent, INFINITE);  // browser gone: stop winws2 and leave
    StopChild();
    ExitProcess(0);
  }).detach();

  std::string buf(262144, '\0');
  for (;;) {
    if (!ConnectNamedPipe(pipe, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) {
      Sleep(200);
      continue;
    }
    ULONG client = 0;
    if (GetNamedPipeClientProcessId(pipe, &client) && client == parent_pid) {
      DWORD got = 0;
      while (ReadFile(pipe, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr) && got) {
        std::string reply = Handle(buf.substr(0, got)).dump(-1, ' ', false, json::error_handler_t::replace);
        DWORD wrote = 0;
        if (!WriteFile(pipe, reply.data(), static_cast<DWORD>(reply.size()), &wrote, nullptr)) break;
      }
    }
    DisconnectNamedPipe(pipe);
  }
}
