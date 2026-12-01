#include "store/settings.h"

#include "common/util.h"

#include <algorithm>
#include <vector>

namespace rb::store {
namespace {

using nlohmann::json;
enum class Kind { Bool, Int, String, Enum };
enum class Format { None, Accent, Search, ProbeTargets };
struct Setting {
  const char* path;
  Kind kind;
  json default_value;
  const char* description;
  int min = 0;
  int max = 0;
  std::string_view choices{};
  Format format = Format::None;
};

const auto& Schema() {
  static const Setting entries[] = {
      {"ui.theme", Kind::Enum, "system", "Browser color scheme", 0, 0, "system|light|dark"},
      {"ui.accent", Kind::String, "#3d7eff", "Accent color in #rrggbb format", 0, 0, {}, Format::Accent},
      {"ui.tab_layout", Kind::Enum, "horizontal", "Tab strip layout", 0, 0, "horizontal|vertical"},
      {"ui.restore_session", Kind::Bool, true, "Restore the previous session at startup"},
      {"ui.homepage", Kind::String, "about:home", "Home page URL"},
      {"ui.search_template", Kind::String, "https://duckduckgo.com/?q=%s",
       "Search URL with %s for the query", 0, 0, {}, Format::Search},
      {"mem.enabled", Kind::Bool, true, "Apply the adaptive memory policy"},
      {"mem.freeze_after_sec", Kind::Int, 120, "Seconds of idle time before freezing", 10, 86400},
      {"mem.discard_after_sec", Kind::Int, 1800, "Seconds of idle time before discarding", 30, 604800},
      {"mem.max_loaded_tabs", Kind::Int, 0, "Maximum loaded tabs, with 0 for no cap", 0, 500},
      {"mem.freeze_enabled", Kind::Bool, true, "Allow background tab freezing"},
      {"mem.discard_enabled", Kind::Bool, true, "Allow background tab discarding"},
      {"cache.enabled", Kind::Bool, true, "Enable the cache"},
      {"cache.max_disk_mb", Kind::Int, 8192, "Disk cache capacity in MiB", 256, 1048576},
      {"cache.max_entry_mb", Kind::Int, 4096, "Maximum cache entry size in MiB", 1, 65536},
      {"cache.l1_mb", Kind::Int, 128, "In-memory cache capacity in MiB", 16, 4096},
      {"media.buffer_mode", Kind::Enum, "adaptive", "Media buffering strategy", 0, 0,
       "economy|balanced|extended|full|adaptive"},
      {"media.prefetch", Kind::Bool, true, "Enable media prefetch"},
      {"net.mode", Kind::Enum, "direct", "Network routing mode", 0, 0, "direct|proxy|dpi"},
      {"net.active_profile", Kind::String, "", "Active network profile identifier"},
      {"net.active_strategy", Kind::String, "", "Active network strategy identifier"},
      {"net.dns.mode", Kind::Enum, "system", "DNS resolver mode", 0, 0, "system|doh"},
      {"net.dns.provider", Kind::String, "", "DNS provider identifier"},
      {"net.dns.custom_template", Kind::String, "", "Custom DNS-over-HTTPS template"},
      {"net.dns.config_id", Kind::String, "", "DNS provider configuration identifier"},
      {"net.auto_recover", Kind::Bool, true, "Attempt network recovery automatically"},
      {"net.probe_targets", Kind::String,
       "https://www.gstatic.com/generate_204,https://cp.cloudflare.com/generate_204",
       "Comma-separated HTTPS probe URLs", 0, 0, {}, Format::ProbeTargets},
      {"net.dpi_targets", Kind::String,
       "https://www.youtube.com/generate_204,https://discord.com/api/v9/gateway,https://rutracker.org/forum/index.php",
       "Comma-separated HTTPS URLs used to score DPI strategies", 0, 0, {}, Format::ProbeTargets},      {"update.manifest_url", Kind::String, "", "Update manifest URL. Empty disables server contact"},
      {"update.auto_check", Kind::Bool, false, "Check for updates automatically"},
      {"privacy.do_not_track", Kind::Bool, false, "Send the Do Not Track preference"},
      {"downloads.dir", Kind::String, "", "Download directory. Empty uses the browser default"},
      {"downloads.ask_where", Kind::Bool, false, "Ask where to save each download"},
  };
  return entries;
}

const Setting* Find(std::string_view path) {
  const auto& schema = Schema();
  const auto it = std::find_if(std::begin(schema), std::end(schema),
                               [path](const Setting& entry) { return path == entry.path; });
  return it == std::end(schema) ? nullptr : it;
}

const char* KindName(Kind kind) {
  switch (kind) {
    case Kind::Bool: return "bool";
    case Kind::Int: return "int";
    case Kind::String: return "string";
    case Kind::Enum: return "enum";
  }
  return "";
}

const char* Invalid(const Setting& entry, const json& value) {
  if (entry.kind == Kind::Bool) return value.is_boolean() ? nullptr : "Expected a boolean";
  if (entry.kind == Kind::Int) {
    if (!value.is_number_integer()) return "Expected an integer";
    // JSON unsigned and signed integers may both exceed the setting's int range.
    const double number = value.get<double>();
    return number >= entry.min && number <= entry.max ? nullptr : "Integer is out of range";
  }
  if (!value.is_string()) return "Expected a string";
  const auto& str = value.get_ref<const std::string&>();
  if (entry.kind == Kind::Enum) {
    const auto choices = rb::Split(entry.choices, '|');
    if (std::find(choices.begin(), choices.end(), str) == choices.end()) return "Invalid enum value";
  }
  if (entry.format == Format::Accent &&
      (str.size() != 7 || str.front() != '#' ||
       str.find_first_not_of("0123456789abcdefABCDEF", 1) != std::string::npos)) {
    return "Expected an accent color in #rrggbb format";
  }
  if (entry.format == Format::Search && str.find("%s") == std::string::npos) {
    return "Search template must contain %s";
  }
  if (entry.format == Format::ProbeTargets) {
    for (const auto& part : rb::Split(str, ',', true)) {
      const auto url = rb::Trim(part);
      if (!rb::StartsWith(url, "https://") || rb::UrlHost(url).empty() ||
          url.find_first_of(" \t\r\n") != std::string::npos) return "Expected comma-separated HTTPS URLs";
    }
    if (str.empty()) return "Expected comma-separated HTTPS URLs";
  }
  return nullptr;
}

const json* AtPath(const json& root, std::string_view path) {
  auto* node = &root;
  for (const auto& part : rb::Split(path, '.')) {
    if (!node->is_object()) return nullptr;
    const auto it = node->find(part);
    if (it == node->end()) return nullptr;
    node = &*it;
  }
  return node;
}

void Put(json& root, std::string_view path, const json& value) {
  auto* node = &root;
  for (const auto& part : rb::Split(path, '.')) {
    if (!node->is_object()) *node = json::object();
    node = &(*node)[part];
  }
  *node = value;
}

bool Report(std::string* err, const char* message) noexcept {
  if (err) {
    try {
      *err = message;
    } catch (...) {
    }
  }
  return false;
}

bool Matches(std::string_view prefix, std::string_view path) {
  return prefix.empty() || prefix == path ||
         (path.starts_with(prefix) && (prefix.back() == '.' || path[prefix.size()] == '.'));
}

}  // namespace

bool Settings::Open(const std::filesystem::path& profile_dir, std::string* err) try {
  std::lock_guard lock(mutex_);
  if (err) err->clear();
  auto file = profile_dir / "settings.json";
  auto overrides = json::object();
  std::error_code ec;
  const bool exists = std::filesystem::exists(file, ec);
  if (ec) return Report(err, "Could not inspect settings.json");
  if (exists) {
    const auto data = rb::ReadFile(file);
    if (!data) return Report(err, "Could not read settings.json");
    const auto loaded = json::parse(*data, nullptr, false);
    if (!loaded.is_object()) {
      auto bad = file;
      bad += L".bad";
      for (unsigned suffix = 1; std::filesystem::exists(bad, ec) && !ec; ++suffix) {
        bad = file;
        bad += L".bad." + std::to_wstring(suffix);
      }
      if (!ec) std::filesystem::rename(file, bad, ec);
      if (ec) return Report(err, "Could not quarantine malformed settings.json");
      Report(err, "Malformed settings.json was quarantined. Using defaults");
    } else {
      // Preserve keys from newer versions on disk while exposing only known settings.
      overrides = loaded;
    }
  }
  file_.swap(file);
  overrides_.swap(overrides);
  return true;
} catch (...) {
  return Report(err, "Could not load settings");
}

json Settings::GetValue(std::string_view path) const {
  std::lock_guard lock(mutex_);
  const auto* entry = Find(path);
  if (!entry) return nullptr;
  const auto* value = AtPath(overrides_, path);
  return value && !Invalid(*entry, *value) ? *value : entry->default_value;
}

bool Settings::Set(std::string_view path, const json& value, std::string* err) try {
  std::vector<std::shared_ptr<const Callback>> callbacks;
  std::string changed_path;
  json changed_value;
  {
    std::lock_guard lock(mutex_);
    if (err) err->clear();
    const auto* entry = Find(path);
    if (!entry) return Report(err, "Unknown setting path");
    if (const auto* invalid = Invalid(*entry, value)) return Report(err, invalid);
    if (file_.empty()) return Report(err, "Open the settings before saving");
    const auto* stored = AtPath(overrides_, path);
    const auto& previous = stored && !Invalid(*entry, *stored) ? *stored : entry->default_value;
    if (previous == value) return true;
    changed_path = entry->path;
    for (const auto& [token, subscription] : subscriptions_) {
      if (Matches(subscription.prefix, path)) callbacks.push_back(subscription.callback);
    }
    if (!callbacks.empty()) changed_value = value;
    auto updated = overrides_;
    Put(updated, path, value);
    if (!rb::WriteFileAtomic(file_, updated.dump(2))) return Report(err, "Could not save settings.json");
    overrides_.swap(updated);
  }
  for (const auto& callback : callbacks) {
    try {
      (*callback)(changed_path, changed_value);
    } catch (...) {
      // The write is already committed. Continue delivering to other subscribers.
    }
  }
  return true;
} catch (...) {
  return Report(err, "Could not save setting");
}

Settings::Token Settings::Subscribe(std::string_view prefix, Callback callback) try {
  if (!callback) return 0;
  Subscription subscription{std::string(prefix), std::make_shared<Callback>(std::move(callback))};
  std::lock_guard lock(mutex_);
  if (!next_token_) return 0;
  const auto token = next_token_++;
  subscriptions_.emplace(token, std::move(subscription));
  return token;
} catch (...) {
  return 0;
}

void Settings::Unsubscribe(Token token) try {
  // Destroy the callback outside the lock, including any state it holds.
  decltype(subscriptions_)::node_type removed;
  {
    std::lock_guard lock(mutex_);
    removed = subscriptions_.extract(token);
  }
} catch (...) {
}

json Settings::Dump() const try {
  std::lock_guard lock(mutex_);
  auto result = json::object();
  for (const auto& entry : Schema()) {
    const auto* value = AtPath(overrides_, entry.path);
    json metadata = {{"type", KindName(entry.kind)}, {"default", entry.default_value},
                     {"min", nullptr}, {"max", nullptr}, {"enum", nullptr},
                     {"description", entry.description}};
    if (entry.kind == Kind::Int) {
      metadata["min"] = entry.min;
      metadata["max"] = entry.max;
    }
    if (entry.kind == Kind::Enum) metadata["enum"] = rb::Split(entry.choices, '|');
    result[entry.path] = {{"value", value && !Invalid(entry, *value) ? *value : entry.default_value},
                          {"metadata", std::move(metadata)}};
  }
  return result;
} catch (...) {
  return nullptr;
}

}  // namespace rb::store
