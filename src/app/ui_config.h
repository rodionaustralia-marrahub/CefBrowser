// The stored UI layout (zones, theme, hotkeys), its validation and the accelerator table.
// Every layout passes rb::ui::Sanitize before it is stored, applied or handed to the shell.
#pragma once
#include <map>
#include <string>
#include <vector>

#include "base.h"
#include "include/cef_browser.h"

namespace rbapp {

class Ipc;

class UiConfig {
 public:
  void Start(Ipc* ipc);
  const json& config() const { return config_; }
  json Set(const json& cfg, std::vector<std::string>* issues);  // validate, apply, persist, notify
  void Reset();
  // Accelerators: the user's table over the built-in one. True when the key was handled.
  bool Shortcut(const CefKeyEvent& e);

 private:
  void Apply(const json& before);
  void RebuildKeys();
  json Payload(const std::vector<std::string>& issues);
  json config_;
  bool capturing_ = false;  // the hotkey editor is recording a chord: accelerators are off
  std::vector<std::string> load_issues_;
  std::vector<json> user_templates_;
  std::map<uint32_t, std::string> keys_;  // (modifier bits << 16 | virtual key) -> command
};

struct CommandInfo {
  const char* name;
  const char* title;
};
const std::vector<CommandInfo>& Commands();
bool RunCommand(const std::string& name);  // client.cc

}  // namespace rbapp
