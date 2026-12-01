// Shared app-side helpers: thread hops, JSON alias, paths.
#pragma once
#include <filesystem>
#include <functional>
#include <string>

#include "include/cef_callback.h"
#include "include/cef_task.h"
#include "include/cef_thread.h"
#include "json.hpp"

namespace rbapp {

using json = nlohmann::json;

class FnTask : public CefTask {
 public:
  explicit FnTask(std::function<void()> fn) : fn_(std::move(fn)) {}
  void Execute() override { fn_(); }

 private:
  std::function<void()> fn_;
  IMPLEMENT_REFCOUNTING(FnTask);
};

// CEF 158 calls the completion callback of CloseAllConnections/ClearHttpCache without a null check.
class NoopCompletion : public CefCompletionCallback {
 public:
  void OnComplete() override {}
  IMPLEMENT_REFCOUNTING(NoopCompletion);
};

inline void PostUI(std::function<void()> fn) { CefPostTask(TID_UI, new FnTask(std::move(fn))); }
inline void PostUIDelayed(std::function<void()> fn, int64_t ms) { CefPostDelayedTask(TID_UI, new FnTask(std::move(fn)), ms); }
inline void PostIO(std::function<void()> fn) { CefPostTask(TID_IO, new FnTask(std::move(fn))); }

// Where things live. Filled once in main before CefInitialize.
struct Paths {
  std::filesystem::path exe_dir;      // CefBrowser.exe, ui/, resources/, bin/
  std::filesystem::path data_root;    // portable: <exe_dir>/data, else %LOCALAPPDATA%/CefBrowser
  std::filesystem::path profile_dir;  // <data_root>/profiles/<name>
  std::string profile_name;
  bool portable = false;
};
Paths& GetPaths();

inline const char kInternalOrigin[] = "rb://app";
// "about:history" <-> "rb://app/history.html". Returns empty when |url| is not an internal alias.
std::string AboutToInternal(const std::string& url);
std::string InternalToAbout(const std::string& url);
bool IsInternalUrl(const std::string& url);

}  // namespace rbapp
