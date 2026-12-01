#pragma once
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rb::net {
struct Strategy {
  std::string id, name, source;
  std::vector<std::string> args;
  std::string notes;
  int64_t created = 0;
};

struct Issue {
  enum Severity { Error, Warning } severity;
  int arg_index;  // -1 for issues affecting the whole strategy.
  std::string message;
};

struct BatVars {
  std::filesystem::path bin, lists, lua, dp0;
  std::string game_filter, game_filter_tcp, game_filter_udp;
};

std::optional<Strategy> ParseFlowsealBat(std::string_view text, std::string_view file_name,
                                         const BatVars& vars, std::string* error = nullptr);
// Reads valid presets in file-name order. Directory defaults supply empty path fields.
std::vector<Strategy> LoadFlowsealLibrary(const std::filesystem::path& directory,
                                          const BatVars& vars = {});

struct ValidateContext {
  bool check_files = false;
  std::filesystem::path working_directory;  // Base for relative file options.
};
std::vector<Issue> Validate(const Strategy& strategy, const ValidateContext& context = {});
// Pass the result directly to CreateProcessW after UTF-8 conversion. Never use cmd.exe.
std::string ToCommandLine(const Strategy& strategy, std::string_view exe_path);
std::string ExportJson(const std::vector<Strategy>& strategies);
std::vector<Strategy> ImportJson(std::string_view text, std::string* error = nullptr);

struct Record {
  enum class Action { Applied, RolledBack, Evaluated, Failed };
  int64_t ts = 0;
  std::string strategy_id, name;
  Action action = Action::Applied;
  double score = 0;
  std::string detail;
};

// One instance per log. Reads and writes are serialized through that instance.
class StrategyHistory {
 public:
  explicit StrategyHistory(std::filesystem::path path);
  bool Append(const Record& record);
  std::vector<Record> Last(size_t n) const;  // Newest first.
  std::optional<Record> LastGood() const;

 private:
  std::filesystem::path path_;
  mutable std::mutex mutex_;
};

struct EvalSample {
  std::string target;
  bool ok = false;
  double ms = 0;
};
double ScoreStrategy(const std::vector<EvalSample>& samples);
bool ShouldRollback(double new_score, double previous_score);
bool ShouldRollback(const std::vector<EvalSample>& current, const std::vector<EvalSample>& previous);
}
