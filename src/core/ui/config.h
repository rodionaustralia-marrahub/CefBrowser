#pragma once
#include "json.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace rb::ui {
using json = nlohmann::json;

struct Component {
  const char* id;
  const char* title;
  bool mandatory;
  bool horizontal_only;
  bool panel;
  bool multi;
};
const std::vector<Component>& Components();
const Component* FindComponent(std::string_view id);

json DefaultConfig();
const std::vector<json>& BuiltinTemplates();

// Appends Russian diagnostics for corrections when issues is supplied.
json Sanitize(const json& input, const std::vector<std::string>& commands,
              std::vector<std::string>* issues);
// Imports up to 256 KiB of JSON. Invalid JSON falls back to Minimal.
json SanitizeText(std::string_view text, const std::vector<std::string>& commands,
                  std::vector<std::string>* issues);

struct Chord { bool ctrl = false, alt = false, shift = false; int vk = 0; };
bool ParseChord(std::string_view text, Chord* out);
std::string ChordToString(const Chord& c);
}
