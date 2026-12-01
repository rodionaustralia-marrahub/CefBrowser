#include "net/zapret.h"
#include "net/detail.h"
#include "json.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <deque>
#include <fstream>
#include <map>
#include <set>

namespace rb::net {
using nlohmann::json;
namespace {
std::string Directory(const std::filesystem::path& path) {
  auto value = path.u8string();
  if (!value.empty() && value.back() != '/' && value.back() != '\\') value += u8'\\';
  return {value.begin(), value.end()};
}

std::optional<std::vector<std::string>> BatTokens(std::string_view line) {
  std::vector<std::string> tokens;
  std::string token;
  bool quoted = false;
  bool started = false;
  for (const char c : line) {
    if (c == '"') {
      quoted = !quoted;
      started = true;
    } else if (!quoted && (c == ' ' || c == '\t')) {
      if (started) tokens.push_back(std::move(token));
      token.clear();
      started = false;
    } else if (!quoted && std::string_view("&|<>^").find(c) != std::string_view::npos) {
      return {};
    } else {
      token += c;
      started = true;
    }
  }
  if (quoted) return {};
  if (started) tokens.push_back(std::move(token));
  return tokens;
}

std::optional<std::string> Expand(std::string_view token, const BatVars& vars) {
  const std::pair<std::string_view, std::string> values[] = {
      {"%BIN%", Directory(vars.bin)}, {"%LISTS%", Directory(vars.lists)},
      {"%LUA%", Directory(vars.lua)}, {"%~dp0", Directory(vars.dp0)},
      {"%GameFilter%", vars.game_filter}, {"%GameFilterTCP%", vars.game_filter_tcp},
      {"%GameFilterUDP%", vars.game_filter_udp}};
  std::string output;
  while (!token.empty()) {
    auto next = token.find('%');
    output += token.substr(0, next);
    if (next == token.npos) break;
    token.remove_prefix(next);
    auto entry = std::find_if(std::begin(values), std::end(values), [&](const auto& value) {
      return IEquals(token.substr(0, value.first.size()), value.first);
    });
    if (entry == std::end(values)) return {};
    output += entry->second;
    token.remove_prefix(entry->first.size());
  }
  if (output.find_first_of("%^\r\n") != output.npos || output.find('\0') != output.npos) return {};
  return output;
}

std::string_view Key(std::string_view arg) { return arg.substr(0, arg.find('=')); }

bool PortOption(std::string_view name) {
  return name == "--filter-tcp" || name == "--filter-udp" ||
         name == "--wf-tcp-in" || name == "--wf-tcp-out" ||
         name == "--wf-udp-in" || name == "--wf-udp-out";
}

bool GameVariable(std::string_view item) {
  return IEquals(item, "%GameFilter%") || IEquals(item, "%GameFilterTCP%") ||
         IEquals(item, "%GameFilterUDP%");
}

bool GlobalOption(std::string_view name) {
  return StartsWith(name, "--wf-") || StartsWith(name, "--ctrack-") ||
         StartsWith(name, "--ipcache-") || StartsWith(name, "--ssid-") ||
         StartsWith(name, "--nlm-") || name == "--comment" || name == "--debug" ||
         name == "--intercept" || name == "--server" || name == "--payload-disable" ||
         name == "--reasm-disable" || name == "--writable" || name == "--blob" ||
         name == "--lua-init" || name == "--lua-gc";
}

bool ReadArgs(const std::vector<std::string>& tokens, size_t first, const BatVars& vars,
              std::vector<std::string>& args) {
  std::vector<std::string> profile;
  bool drop = false, first_profile = true, kept_profile = false;
  const auto flush = [&] {
    if (drop) {
      if (first_profile)
        for (const auto& arg : profile)
          if (GlobalOption(Key(arg))) args.push_back(arg);
      return;
    }
    if (!kept_profile && !profile.empty() && Key(profile.front()) == "--new") {
      if (profile.front().size() > 6) profile.front().replace(0, 5, "--name");
      else profile.erase(profile.begin());
    }
    args.insert(args.end(), profile.begin(), profile.end());
    kept_profile = true;
  };
  for (size_t i = first; i < tokens.size(); ++i) {
    const std::string_view token = tokens[i];
    const auto name = Key(token);
    if (name == "--new") {
      flush();
      profile.clear();
      drop = false;
      first_profile = false;
    }
    if (PortOption(name) && name.size() < token.size()) {
      std::string arg = std::string(name) + '=';
      bool first_item = true;
      for (const auto& item : Split(token.substr(name.size() + 1), ',', true)) {
        auto expanded = Expand(item, vars);
        if (!expanded) return false;
        if (expanded->empty() && GameVariable(item)) continue;
        if (!first_item) arg += ',';
        arg += *expanded;
        first_item = false;
      }
      if (first_item) {
        if (StartsWith(name, "--filter-")) drop = true;
      } else {
        profile.push_back(std::move(arg));
      }
    } else {
      auto arg = Expand(token, vars);
      if (!arg) return false;
      profile.push_back(std::move(*arg));
    }
  }
  flush();
  return !args.empty();
}

enum class Arity { Flag, Required, Optional };
constexpr std::string_view kFlags[] = {"--version", "--dry-run", "--skip"};
constexpr std::string_view kOptional[] = {
    "--ctrack-disable", "--payload-disable", "--server", "--ipcache-hostname", "--reasm-disable",
    "--wf-tcp-empty", "--ssid-filter-neg", "--nlm-filter-neg", "--nlm-list", "--writable",
    "--new", "--template", "--cookie", "--hostlist-auto-retrans-reset"};
constexpr std::string_view kRequired[] = {
    "--debug", "--comment", "--intercept", "--ctrack-timeouts", "--ipcache-lifetime",
    "--wf-iface", "--wf-l3", "--wf-tcp-in", "--wf-tcp-out", "--wf-udp-in", "--wf-udp-out",
    "--wf-icmp-in", "--wf-icmp-out", "--wf-ipp-in", "--wf-ipp-out", "--wf-raw-part",
    "--wf-raw-filter", "--wf-filter-lan", "--wf-filter-loopback", "--wf-priority",
    "--wf-raw", "--wf-dup-check", "--wf-save", "--ssid-filter", "--nlm-filter", "--blob",
    "--lua-init", "--lua-gc", "--name", "--import", "--filter-l3", "--filter-tcp", "--filter-udp",
    "--filter-icmp", "--filter-ipp", "--filter-l7", "--ipset", "--ipset-ip", "--ipset-exclude",
    "--ipset-exclude-ip", "--hostlist", "--hostlist-domains", "--hostlist-exclude",
    "--hostlist-exclude-domains", "--hostlist-auto", "--hostlist-auto-fail-threshold",
    "--hostlist-auto-fail-time", "--hostlist-auto-retrans-threshold", "--hostlist-auto-retrans-maxseq",
    "--hostlist-auto-incoming-maxseq", "--hostlist-auto-udp-out", "--hostlist-auto-udp-in",
    "--hostlist-auto-debug", "--payload", "--out-range", "--in-range", "--lua-desync"};

template <size_t N>
bool Contains(const std::string_view (&values)[N], std::string_view value) {
  return std::find(std::begin(values), std::end(values), value) != std::end(values);
}

std::optional<Arity> OptionArity(std::string_view name) {
  if (Contains(kFlags, name)) return Arity::Flag;
  if (Contains(kOptional, name)) return Arity::Optional;
  if (Contains(kRequired, name)) return Arity::Required;
  return {};
}

int Port(std::string_view value) {
  if (value.empty()) return 0;
  int port = 0;
  const auto end = value.data() + value.size();
  const auto parsed = std::from_chars(value.data(), end, port);
  return parsed.ec == std::errc{} && parsed.ptr == end && port >= 1 && port <= 65535 ? port : 0;
}

bool ValidPorts(std::string_view value, bool wildcard) {
  if (wildcard && value == "*") return true;
  for (const auto& item : Split(value, ',', true)) {
    auto range = std::string_view(item);
    if (StartsWith(range, "~")) range.remove_prefix(1);
    const auto dash = range.find('-');
    const int low = Port(range.substr(0, dash));
    if (!low || (dash != range.npos && Port(range.substr(dash + 1)) < low)) return false;
  }
  return true;
}

std::optional<std::string_view> InputFile(std::string_view name, std::string_view value) {
  if (name == "--hostlist" || name == "--hostlist-exclude" ||
      name == "--ipset" || name == "--ipset-exclude" || name == "--hostlist-auto")
    return value;
  if (name == "--blob") {
    const auto colon = value.find(':');
    if (colon == value.npos) return {};
    value.remove_prefix(colon + 1);
    if (StartsWith(value, "+")) {
      const auto at = value.find('@');
      if (at == value.npos) return {};
      value.remove_prefix(at);
    }
  }
  if (name == "--blob" || name == "--lua-init" || name == "--wf-raw" ||
      name == "--wf-raw-filter" || name == "--wf-raw-part") {
    if (StartsWith(value, "@") || StartsWith(value, "\"@")) return value;
  }
  return {};
}

std::string_view Unquote(std::string_view value) {
  if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
    value = value.substr(1, value.size() - 2);
  return value;
}

bool FileExists(std::string_view value, const ValidateContext& context) {
  value = Unquote(value);
  if (StartsWith(value, "@")) value.remove_prefix(1);
  value = Unquote(value);
  if (value.empty()) return false;
  std::error_code ec;
  const auto path = std::filesystem::path(Utf8ToWide(value));
  return std::filesystem::is_regular_file(context.working_directory / path, ec);
}

std::string Quote(std::string_view arg) {
  if (!arg.empty() && arg.find_first_of(" \t\"") == arg.npos) return std::string(arg);
  std::string result = "\"";
  size_t backslashes = 0;
  for (char c : arg) {
    if (c == '\\') {
      ++backslashes;
      continue;
    }
    result.append(c == '"' ? 2 * backslashes + 1 : backslashes, '\\');
    result += c;
    backslashes = 0;
  }
  result.append(2 * backslashes, '\\');
  return result + '"';
}

constexpr std::array<std::string_view, 4> kActions{"applied", "rolled_back", "evaluated", "failed"};

std::optional<Record> ReadRecord(std::string_view line) {
  try {
    const auto j = json::parse(line);
    const auto action = j.at("action").get<std::string>();
    auto it = std::find(kActions.begin(), kActions.end(), action);
    if (it == kActions.end()) return {};
    Record record{j.at("ts").get<int64_t>(), j.at("strategy_id").get<std::string>(),
                  j.at("name").get<std::string>(), static_cast<Record::Action>(it - kActions.begin()),
                  j.at("score").get<double>(), j.at("detail").get<std::string>()};
    if (!std::isfinite(record.score) || record.strategy_id.empty()) return {};
    return record;
  } catch (...) {
    return {};
  }
}
}

std::optional<Strategy> ParseFlowsealBat(std::string_view text, std::string_view file_name,
                                         const BatVars& vars, std::string* error) {
  if (error) error->clear();
  try {
    if (StartsWith(text, "\xef\xbb\xbf")) text.remove_prefix(3);
    std::string logical_line;
    for (const auto& raw : Split(text, '\n', true)) {
      const auto last = raw.find_last_not_of(" \t\r");
      if (last == raw.npos) continue;
      const auto line = std::string_view(raw).substr(0, last + 1);
      if (EndsWith(line, "^")) {
        logical_line += line.substr(0, line.size() - 1);
        continue;
      }
      logical_line += line;
      const auto command = Trim(logical_line);
      logical_line.clear();
      const auto lower = ToLower(command);
      if (!(StartsWith(lower, "start ") || StartsWith(lower, "start\t") ||
            StartsWith(lower, "@start ") || StartsWith(lower, "@start\t")) ||
          lower.find("%bin%winws2.exe") == lower.npos) continue;
      const auto tokens = BatTokens(command);
      if (tokens && tokens->size() >= 5 && IEquals((*tokens)[2], "/min") &&
          IEquals((*tokens)[3], "%BIN%winws2.exe")) {
        const auto path = std::filesystem::path(Utf8ToWide(file_name));
        auto file = path.filename().u8string();
        auto stem = path.stem().u8string();
        Strategy result{detail::NewId(), {stem.begin(), stem.end()},
                        "flowseal:" + std::string(file.begin(), file.end()), {}, {}, NowSec()};
        if (!result.id.empty() && ReadArgs(*tokens, 4, vars, result.args)) return result;
      }
      detail::Fail(error, "Invalid winws2 start command or unresolved batch variable");
      return {};
    }
    detail::Fail(error, "No winws2 preset command found");
  } catch (...) {
    detail::Fail(error, "Could not parse Flowseal preset");
  }
  return {};
}

std::vector<Strategy> LoadFlowsealLibrary(const std::filesystem::path& directory, const BatVars& vars) {
  std::vector<Strategy> result;
  try {
    auto paths = vars;
    if (paths.dp0.empty()) paths.dp0 = directory;
    if (paths.bin.empty()) paths.bin = directory / "bin";
    if (paths.lists.empty()) paths.lists = directory / "lists";
    if (paths.lua.empty()) paths.lua = directory / "lua";
    std::error_code ec;
    std::vector<std::filesystem::path> presets;
    for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
      if (IEquals(it->path().extension().string(), ".bat")) presets.push_back(it->path());
    }
    std::sort(presets.begin(), presets.end());
    for (const auto& file : presets) {
      const auto data = ReadFile(file);
      if (!data) continue;
      const auto name = file.filename().u8string();
      auto strategy = ParseFlowsealBat(*data, std::string(name.begin(), name.end()), paths);
      if (strategy) result.push_back(std::move(*strategy));
    }
  } catch (...) {
    return {};
  }
  return result;
}

std::vector<Issue> Validate(const Strategy& strategy, const ValidateContext& context) {
  constexpr std::string_view refused[] = {"--daemon", "--pidfile", "--user", "--uid", "--chdir"};
  constexpr std::string_view capture_filters[] = {
      "--wf-tcp-in", "--wf-tcp-out", "--wf-udp-in", "--wf-udp-out", "--wf-icmp-in", "--wf-icmp-out",
      "--wf-ipp-in", "--wf-ipp-out", "--wf-raw", "--wf-raw-part", "--wf-raw-filter"};
  std::vector<Issue> issues;
  bool capture = false, lua_init = false;
  int desync = -1, profile_start = 0;
  bool profile_has_filter = false, profile_has_options = false, previous_new = false;
  for (size_t i = 0; i < strategy.args.size(); ++i) {
    const int index = static_cast<int>(i);
    const std::string_view arg = strategy.args[i];
    const auto name = Key(arg);
    const bool has_value = name.size() != arg.size();
    const auto value = has_value ? arg.substr(name.size() + 1) : std::string_view{};
    if (arg.find('\0') != arg.npos || arg.find_first_of("\r\n") != arg.npos) {
      issues.push_back({Issue::Error, index, "Invalid control character in argument"});
      continue;
    }
    const auto normalized = ToLower(std::string(name));
    if (Contains(refused, normalized) || normalized.find("mtu") != normalized.npos) {
      issues.push_back({Issue::Error, index, "Option is outside packet strategy scope"});
      continue;
    }
    const auto arity = OptionArity(name);
    if (!arity) {
      issues.push_back({Issue::Error, index, "Unknown winws2 option"});
      continue;
    }
    if ((*arity == Arity::Required && value.empty()) || (*arity == Arity::Flag && has_value) ||
        (has_value && value.empty() && *arity == Arity::Optional)) {
      issues.push_back({Issue::Error, index, value.empty() && *arity != Arity::Flag
          ? "Option needs a value" : "Flag does not take a value"});
      continue;
    }
    if (PortOption(name) && !ValidPorts(value, StartsWith(name, "--filter-"))) {
      issues.push_back({Issue::Error, index, "Invalid port list or range"});
      continue;
    }
    if (context.check_files) {
      const auto file = InputFile(name, value);
      if (file && !FileExists(*file, context))
        issues.push_back({Issue::Error, index, "Referenced input file does not exist"});
    }
    capture = capture || Contains(capture_filters, name);
    lua_init = lua_init || name == "--lua-init";
    if (name == "--lua-desync" && desync < 0) desync = index;
    if (name == "--new") {
      if (i == 0 || i + 1 == strategy.args.size() || previous_new)
        issues.push_back({Issue::Warning, index, "Empty profile at --new"});
      if (profile_has_options && !profile_has_filter)
        issues.push_back({Issue::Warning, profile_start, "Profile has no filter, template or import"});
      profile_start = index;
      profile_has_filter = profile_has_options = false;
    } else {
      profile_has_filter = profile_has_filter || StartsWith(name, "--filter-") ||
                           name == "--template" || name == "--import";
      profile_has_options = true;
    }
    previous_new = name == "--new";
  }
  if (!profile_has_filter && (profile_has_options || strategy.args.empty()))
    issues.push_back({Issue::Warning, profile_start, "Profile has no filter, template or import"});
  if (!capture) issues.push_back({Issue::Error, -1, "No WinDivert capture filter"});
  if (desync >= 0 && !lua_init)
    issues.push_back({Issue::Error, desync, "Lua desync requires --lua-init"});
  return issues;
}

std::string ToCommandLine(const Strategy& strategy, std::string_view exe_path) {
  if (exe_path.empty() || exe_path.find('\0') != exe_path.npos) return {};
  auto line = Quote(exe_path);
  for (const auto& arg : strategy.args) {
    if (arg.find('\0') != arg.npos) return {};
    line += ' ' + Quote(arg);
  }
  return line;
}

std::string ExportJson(const std::vector<Strategy>& strategies) {
  try {
    auto entries = json::array();
    for (const auto& p : strategies)
      entries.push_back({{"id", p.id}, {"name", p.name}, {"source", p.source}, {"args", p.args},
                         {"notes", p.notes}, {"created", p.created}});
    return json{{"format", "rb-zapret-strategies"}, {"version", 1}, {"strategies", entries}}.dump(2);
  } catch (...) {
    return {};
  }
}

std::vector<Strategy> ImportJson(std::string_view text, std::string* error) {
  if (error) error->clear();
  try {
    const auto root = json::parse(text);
    const auto& entries = root.at("strategies");
    const auto& version = root.at("version");
    if (root.at("format") != "rb-zapret-strategies" || !version.is_number_integer() ||
        version != 1 || !entries.is_array()) throw std::invalid_argument("Unsupported format");
    std::vector<Strategy> result;
    for (const auto& p : entries) {
      auto id = detail::NewId();
      if (id.empty()) throw std::runtime_error("ID generation failed");
      result.push_back({std::move(id), p.at("name").get<std::string>(), "import",
                        p.at("args").get<std::vector<std::string>>(),
                        p.value("notes", ""), p.value("created", NowSec())});
    }
    return result;
  } catch (...) {
    detail::Fail(error, "Invalid or unsupported strategy JSON");
    return {};
  }
}

StrategyHistory::StrategyHistory(std::filesystem::path path) : path_(std::move(path)) {}

bool StrategyHistory::Append(const Record& record) {
  const auto action = static_cast<size_t>(record.action);
  if (action >= kActions.size() || !std::isfinite(record.score) || record.strategy_id.empty())
    return false;
  try {
    const auto line = json{{"ts", record.ts}, {"strategy_id", record.strategy_id},
                           {"name", record.name}, {"action", kActions[action]},
                           {"score", record.score}, {"detail", record.detail}}.dump() + '\n';
    std::lock_guard lock(mutex_);
    std::error_code ec;
    if (path_.has_parent_path()) std::filesystem::create_directories(path_.parent_path(), ec);
    if (ec) return false;
    std::ifstream previous(path_, std::ios::binary | std::ios::ate);
    bool needs_newline = false;
    if (previous && previous.tellg() > 0) {
      previous.seekg(-1, std::ios::end);
      needs_newline = previous.get() != '\n';
    }
    previous.close();
    std::ofstream file(path_, std::ios::binary | std::ios::app);
    if (needs_newline) file.put('\n');
    file << line;
    file.close();
    return !!file;
  } catch (...) {
    return false;
  }
}

std::vector<Record> StrategyHistory::Last(size_t n) const {
  if (!n) return {};
  std::lock_guard lock(mutex_);
  std::ifstream file(path_, std::ios::binary);
  std::deque<Record> latest;
  for (std::string line; std::getline(file, line);) {
    auto record = ReadRecord(line);
    if (!record) continue;
    if (latest.size() == n) latest.pop_front();
    latest.push_back(std::move(*record));
  }
  return {latest.rbegin(), latest.rend()};
}

std::optional<Record> StrategyHistory::LastGood() const {
  // Keep only the latest applied record per strategy that is still eligible.
  std::lock_guard lock(mutex_);
  std::ifstream file(path_, std::ios::binary);
  std::map<std::string, std::pair<size_t, Record>> applied;
  size_t order = 0;
  for (std::string line; std::getline(file, line);) {
    auto record = ReadRecord(line);
    if (!record) continue;
    if (record->action == Record::Action::Applied) {
      const auto id = record->strategy_id;
      applied[id] = {++order, std::move(*record)};
    } else if (record->action != Record::Action::Evaluated) {
      applied.erase(record->strategy_id);
    }
  }
  auto best = std::max_element(applied.begin(), applied.end(), [](const auto& a, const auto& b) {
    return a.second.first < b.second.first;
  });
  if (best == applied.end()) return {};
  return std::move(best->second.second);
}

double ScoreStrategy(const std::vector<EvalSample>& samples) {
  if (samples.empty()) return 0;
  double reached = 0, latency = 0;
  for (const auto& sample : samples) {
    if (!sample.ok) continue;
    ++reached;
    if (std::isfinite(sample.ms) && sample.ms >= 0) latency += 1.0 / (1.0 + sample.ms / 200.0);
  }
  const auto total = static_cast<double>(samples.size());
  return (99.0 * reached + latency / total) / total;
}

bool ShouldRollback(double new_score, double previous_score) {
  return previous_score - new_score > 10;
}

bool ShouldRollback(const std::vector<EvalSample>& current, const std::vector<EvalSample>& previous) {
  std::set<std::string_view> reachable;
  for (const auto& sample : current)
    if (sample.ok) reachable.insert(sample.target);
  for (const auto& sample : previous)
    if (sample.ok && !reachable.contains(sample.target)) return true;
  return ShouldRollback(ScoreStrategy(current), ScoreStrategy(previous));
}
}
