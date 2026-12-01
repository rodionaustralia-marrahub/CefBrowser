// Entry point. Loaded by bootstrap.exe (renamed CefBrowser.exe) which owns the sandbox.
#include <windows.h>
#include <sddl.h>
#include <shlobj.h>

#include "app.h"
#include "base.h"
#include "common/util.h"
#include "include/cef_command_line.h"
#include "include/cef_sandbox_win.h"
#include "include/cef_version_info.h"
#include "store/settings.h"
#include "updater.h"

namespace rbapp {

Paths& GetPaths() {
  static Paths p;
  return p;
}

namespace {

bool IsElevatedOrHigh() {
  HANDLE tok = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
  bool high = false;
  BYTE buf[256];
  DWORD len = 0;
  if (GetTokenInformation(tok, TokenIntegrityLevel, buf, sizeof buf, &len)) {
    auto* tml = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buf);
    DWORD rid = *GetSidSubAuthority(tml->Label.Sid, *GetSidSubAuthorityCount(tml->Label.Sid) - 1);
    high = rid >= SECURITY_MANDATORY_HIGH_RID;
  }
  CloseHandle(tok);
  return high;
}

// The browser must never run with an administrator token. When started elevated (UAC off, or
// "Run as administrator") it re-launches itself with a restricted medium-integrity copy of its
// own token and exits. Returns true when the caller must exit with |exit_code|.
bool RelaunchDeElevated(int* exit_code, DWORD* child_pid) {
  HANDLE tok = nullptr, restricted = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT, &tok)) return false;
  bool ok = false;
  // LUA_TOKEN: Administrators becomes deny-only and all privileges except SeChangeNotify are removed.
  if (CreateRestrictedToken(tok, LUA_TOKEN, 0, nullptr, 0, nullptr, 0, nullptr, &restricted)) {
    PSID medium = nullptr;
    if (ConvertStringSidToSidW(L"S-1-16-8192", &medium)) {
      TOKEN_MANDATORY_LABEL tml{};
      tml.Label.Attributes = SE_GROUP_INTEGRITY;
      tml.Label.Sid = medium;
      // An administrator token names the Administrators group as default owner. That group is now
      // deny-only, so every object the process creates would fail with "invalid owner" (the Chromium
      // sandbox broker cannot start children then). Own things as the user, like a UAC-filtered token.
      BYTE ubuf[256];
      DWORD ulen = 0;
      bool owner_ok = false;
      if (GetTokenInformation(restricted, TokenUser, ubuf, sizeof ubuf, &ulen)) {
        PSID user = reinterpret_cast<TOKEN_USER*>(ubuf)->User.Sid;
        TOKEN_OWNER to{user};
        BYTE sys[SECURITY_MAX_SID_SIZE];
        DWORD slen = sizeof sys;
        CreateWellKnownSid(WinLocalSystemSid, nullptr, sys, &slen);
        BYTE aclbuf[512];
        PACL acl = reinterpret_cast<PACL>(aclbuf);
        InitializeAcl(acl, sizeof aclbuf, ACL_REVISION);
        AddAccessAllowedAce(acl, ACL_REVISION, GENERIC_ALL, user);
        AddAccessAllowedAce(acl, ACL_REVISION, GENERIC_ALL, sys);
        TOKEN_DEFAULT_DACL td{acl};
        owner_ok = SetTokenInformation(restricted, TokenOwner, &to, sizeof to) &&
                   SetTokenInformation(restricted, TokenDefaultDacl, &td, sizeof td);
      }
      if (owner_ok && SetTokenInformation(restricted, TokenIntegrityLevel, &tml, sizeof(tml) + GetLengthSid(medium))) {
        std::wstring cmd = GetCommandLineW();
        STARTUPINFOW si{sizeof si};
        PROCESS_INFORMATION pi{};
        if (CreateProcessAsUserW(restricted, nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
          *child_pid = pi.dwProcessId;
          CloseHandle(pi.hThread);
          CloseHandle(pi.hProcess);
          ok = true;
        }
      }
      LocalFree(medium);
    }
    CloseHandle(restricted);
  }
  CloseHandle(tok);
  if (!ok) {
    MessageBoxW(nullptr,
                L"CefBrowser was started with administrator rights and could not drop them.\n"
                L"It will not run elevated. Start it from a non-elevated process.",
                L"CefBrowser", MB_ICONERROR);
    *exit_code = 3;
  } else {
    *exit_code = 0;
  }
  return true;
}

void InitPaths(CefRefPtr<CefCommandLine> cl) {
  auto& p = GetPaths();
  wchar_t exe[MAX_PATH * 4];
  GetModuleFileNameW(nullptr, exe, _countof(exe));
  p.exe_dir = std::filesystem::path(exe).parent_path();
  std::error_code ec;
  if (cl->HasSwitch("rb-data-dir")) {
    p.data_root = std::filesystem::path(cl->GetSwitchValue("rb-data-dir").ToWString());
    p.portable = true;
  } else if (std::filesystem::exists(p.exe_dir / "portable.flag", ec)) {
    p.data_root = p.exe_dir / "data";
    p.portable = true;
  } else {
    PWSTR local = nullptr;
    SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local);
    p.data_root = std::filesystem::path(local) / "CefBrowser";
    CoTaskMemFree(local);
  }
  p.profile_name = cl->HasSwitch("profile") ? rb::SanitizeFileName(cl->GetSwitchValue("profile").ToString()) : "Default";
  p.profile_dir = p.data_root / "profiles" / rb::Utf8ToWide(p.profile_name);
  std::filesystem::create_directories(p.profile_dir / "logs", ec);
}

int RunMain(HINSTANCE hInstance, void* sandbox_info) {
  CefRefPtr<CefCommandLine> cl = CefCommandLine::CreateCommandLine();
  cl->InitFromString(::GetCommandLineW());
  const bool is_browser_process = !cl->HasSwitch("type");

  if (is_browser_process) InitPaths(cl);
  if (is_browser_process && IsElevatedOrHigh()) {
    int code = 0;
    DWORD child = 0;
    if (RelaunchDeElevated(&code, &child)) {
      // Started elevated (UAC off / "Run as administrator") with DPI mode configured: this is the only
      // moment a privileged helper can be created without a prompt. The browser itself is already
      // running unprivileged as |child|; the helper serves only that process.
      rb::store::Settings s;
      if (child && s.Open(GetPaths().profile_dir) && s.Get<std::string>("net.mode") == "dpi") {
        std::wstring cmd = L"\"" + (GetPaths().exe_dir / "rb_netsvc.exe").wstring() + L"\" --parent " + std::to_wstring(child);
        STARTUPINFOW si{sizeof si};
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
          CloseHandle(pi.hThread);
          CloseHandle(pi.hProcess);
        }
      }
      return code;
    }
  }

  CefMainArgs main_args(hInstance);
  CefRefPtr<App> app(new App);
  int exit_code = CefExecuteProcess(main_args, app, sandbox_info);
  if (exit_code >= 0) return exit_code;

  if (!sandbox_info) {
    MessageBoxW(nullptr, L"The Chromium sandbox is unavailable; refusing to start without it.", L"CefBrowser", MB_ICONERROR);
    return 4;
  }

  auto& p = GetPaths();
  rb::LogInit(p.profile_dir / "logs" / "browser.log");
  if (ApplyPendingUpdate(p.exe_dir, p.data_root)) {
    // files were swapped: start the new version with the same command line
    std::wstring cmd = GetCommandLineW();
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
      CloseHandle(pi.hThread);
      CloseHandle(pi.hProcess);
      return 0;
    }
  }
  rb::Log("app", "start version " RB_VERSION " profile=" + p.profile_name + (p.portable ? " portable" : ""));

  CefSettings settings;
  CefString(&settings.root_cache_path) = (p.profile_dir / "chromium").wstring();
  CefString(&settings.cache_path) = (p.profile_dir / "chromium").wstring();
  CefString(&settings.log_file) = (p.profile_dir / "logs" / "chromium.log").wstring();
  settings.log_severity = LOGSEVERITY_WARNING;
  settings.persist_session_cookies = 1;
  CefString(&settings.accept_language_list) = "ru-RU,ru,en-US,en";
  settings.background_color = CefColorSetARGB(255, 24, 26, 31);
  // Loopback DevTools port only for the automated tests (tests/integration), never by default.
  if (cl->HasSwitch("rb-test-port")) settings.remote_debugging_port = atoi(cl->GetSwitchValue("rb-test-port").ToString().c_str());

  if (!CefInitialize(main_args, settings, app, sandbox_info)) return CefGetExitCode();
  CefRunMessageLoop();
  app->Shutdown();
  CefShutdown();
  rb::Log("app", "clean exit");
  return 0;
}

}  // namespace
}  // namespace rbapp

CEF_BOOTSTRAP_EXPORT int RunWinMain(HINSTANCE hInstance, LPWSTR, int, void* sandbox_info, cef_version_info_t*) {
  return rbapp::RunMain(hInstance, sandbox_info);
}
