#include "test.h"
#include "common/util.h"
#include "net/zapret.h"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <fstream>

#pragma comment(lib, "shell32.lib")

using namespace rb::net;
namespace {
bool HasIssue(const std::vector<Issue>& issues, Issue::Severity level, int index) {
  return std::any_of(issues.begin(), issues.end(), [&](const Issue& issue) {
    return issue.severity == level && issue.arg_index == index;
  });
}
}

TEST(net_zapret_all_flowseal_presets) {
  const std::filesystem::path root = "third_party/bin/flowseal";
  if (!std::filesystem::exists(root)) {
    std::cout << "    SKIPPED: no Flowseal reference directory\n";
    return;
  }
  auto workspace = std::filesystem::absolute(rbtest::TempDir("net-flowseal"));
  const auto user_lists = workspace / "user lists";
  std::filesystem::create_directories(user_lists);
  // Service-created defaults are absent from a pristine checkout. Use the actual
  // bundled assets for all other file options and materialize these three in temp.
  const std::pair<const char*, const char*> defaults[] = {
      {"ipset-exclude-user.txt", "203.0.113.113/32\n"},
      {"list-general-user.txt", "# Never leave this file empty\ndomain.example.abc\n"},
      {"list-exclude-user.txt", "domain.example.abc\n"}};
  for (const auto& [name, data] : defaults) CHECK(rb::WriteFileAtomic(user_lists / name, data));
  const auto absolute_root = std::filesystem::absolute(root);
  const BatVars vars{absolute_root / "bin", absolute_root / "lists", absolute_root / "lua",
                    absolute_root, "", "", ""};
  size_t preset_count = 0;
  for (const auto& file : std::filesystem::directory_iterator(root)) {
    if (file.path().extension() != ".bat") continue;
    const auto name = file.path().filename().string();
    const auto source = rb::ReadFile(file.path());
    CHECK(source);
    if (!source) continue;
    std::string error;
    auto strategy = ParseFlowsealBat(*source, name, vars, &error);
    if (name == "service.bat") {
      CHECK(!strategy && error == "No winws2 preset command found");
      continue;
    }
    ++preset_count;
    if (!strategy) std::cout << "    " << name << ": " << error << '\n';
    CHECK(strategy);
    if (!strategy) continue;

    for (auto& arg : strategy->args) {
      CHECK(arg.find_first_of("%^") == arg.npos);
      const auto separator = arg.find('=');
      if (separator == arg.npos) continue;
      const auto path = std::filesystem::path(rb::Utf8ToWide(std::string_view(arg).substr(separator + 1)));
      for (const auto& [default_name, data] : defaults) {
        if (path == vars.lists / default_name && !std::filesystem::exists(path))
          arg.replace(separator + 1, std::string::npos, rb::WideToUtf8((user_lists / default_name).native()));
      }
    }
    for (const auto& issue : Validate(*strategy, {true, vars.bin})) {
      if (issue.severity == Issue::Error)
        std::cout << "    " << name << " [" << issue.arg_index << "] " << issue.message << '\n';
      CHECK(issue.severity != Issue::Error);
    }
    CHECK(strategy->name == file.path().stem().string());
    CHECK(strategy->source == "flowseal:" + name);
  }
  CHECK(preset_count > 0);
  CHECK_EQ(LoadFlowsealLibrary(root).size(), preset_count);
}

TEST(net_zapret_expansion_and_profile_dropping) {
  const auto root = std::filesystem::absolute(rbtest::TempDir("net-zapret-vars"));
  BatVars vars{root / "bin", root / "my lists", root / "lua", root, "", "", ""};
  constexpr auto batch = R"(@echo off
start "title %~n0" /min "%BIN%winws2.exe" --wf-tcp-out=443,%GameFilterTCP% ^
 --wf-udp-out=%GameFilterUDP% ^
 --lua-init=@"%LUA%init.lua" ^
 --filter-tcp=443 --hostlist="%LISTS%sites.txt" --new ^
 --filter-tcp=%GameFilter% --name="optional" --new ^
 --filter-udp=443 --ipset-exclude="%~dp0block file.txt"
)";
  auto strategy = ParseFlowsealBat(batch, "test.bat", vars);
  CHECK(strategy);
  if (!strategy) return;
  CHECK_EQ(strategy->args.size(), 7u);
  CHECK_EQ(strategy->args.front(), "--wf-tcp-out=443");
  CHECK(std::none_of(strategy->args.begin(), strategy->args.end(),
      [](const auto& arg) { return arg.find("optional") != arg.npos; }));
  CHECK(Validate(*strategy).empty());
  vars.game_filter = "1000-2000";
  vars.game_filter_tcp = "500";
  vars.game_filter_udp = "53";
  auto enabled = ParseFlowsealBat(batch, "test.bat", vars);
  CHECK(enabled);
  if (enabled) {
    CHECK_EQ(enabled->args[0], "--wf-tcp-out=443,500");
    CHECK_EQ(enabled->args[1], "--wf-udp-out=53");
    CHECK_EQ(enabled->args[6], "--filter-tcp=1000-2000");
  }
  std::string error;
  CHECK(!ParseFlowsealBat("start \"title\" /min \"%BIN%winws2.exe\" --foo=%UNKNOWN%", "bad.bat", vars, &error));
  CHECK(!error.empty());
  CHECK(!ParseFlowsealBat("start \"title\" /min \"%BIN%winws2.exe\" --foo=1 & other", "bad.bat", vars));
  vars.game_filter_tcp.clear();
  auto first = ParseFlowsealBat(R"(start "title" /min "%BIN%winws2.exe" --wf-tcp-out=443 ^
    --filter-tcp=%GameFilterTCP% --new=named --filter-tcp=443
)", "first.bat", vars);
  CHECK(first && first->args == std::vector<std::string>({"--wf-tcp-out=443", "--name=named", "--filter-tcp=443"}));
  auto broken_ports = ParseFlowsealBat(
      "start \"title\" /min \"%BIN%winws2.exe\" --wf-tcp-out=443,,80,%GameFilterTCP% --filter-tcp=443",
      "bad-ports.bat", vars);
  CHECK(broken_ports && HasIssue(Validate(*broken_ports), Issue::Error, 0));
}

TEST(net_zapret_validation_errors_and_warnings) {
  Strategy strategy;
  strategy.args = {"--new", "--new", "--wf-tcp-out=443", "--comment=orphan", "--new",
                   "--unknown=2", "--filter-tcp", "--skip=x", "--filter-udp=0,80",
                   "--filter-tcp=90-80", "--filter-udp=70000", "--filter-udp=53,",
                   "--filter-udp=1,,2", "--filter-udp=~", "--daemon", "--pidfile=path",
                   "--user=name", "--uid=5", "--chdir", "--mtu=1200",
                   "--lua-desync=example", "--new"};
  const auto issues = Validate(strategy);
  for (const auto index : {5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20})
    CHECK(HasIssue(issues, Issue::Error, index));
  for (const auto index : {0, 1, 21}) CHECK(HasIssue(issues, Issue::Warning, index));
  strategy.args = {"--wf-priority=1", "--filter-udp=*", "--lua-init=test"};
  CHECK(HasIssue(Validate(strategy), Issue::Error, -1));
  strategy.args = {"--wf-udp-out=~80-90,65535", "--filter-udp=*", "--lua-init=test", "--lua-desync=name"};
  CHECK(Validate(strategy).empty());
  strategy.args = {"@external-config", "--wf-tcp-out=1", "--import=a"};
  CHECK(HasIssue(Validate(strategy), Issue::Error, 0));
}

TEST(net_zapret_file_options) {
  const auto dir = rbtest::TempDir("net-zapret-files");
  CHECK(rb::WriteFileAtomic(dir / "fixture file", "fixture"));
  Strategy strategy;
  strategy.args = {"--wf-raw=,not-a-file", "--filter-tcp=123", "--hostlist=\"fixture file\"",
                   "--ipset=@\"fixture file\"", "--ipset-exclude=missing",
                   "--hostlist-exclude=\"missing\"", "--lua-init=@\"fixture file\"",
                   "--blob=one:+2@\"fixture file\"", "--blob=two:@missing",
                   "--wf-raw-part=@missing"};
  const auto issues = Validate(strategy, {true, dir});
  for (const auto index : {4, 5, 8, 9}) CHECK(HasIssue(issues, Issue::Error, index));
  CHECK_EQ(issues.size(), 4u);
  CHECK(Validate(strategy, {false, dir}).empty());
}

TEST(net_zapret_command_line_and_json) {
  Strategy strategy{"existing-id", "preset", "user", {"", "--foo=bar baz", "quote\"slash\\",
                   "--path=C:\\some path\\", "bare\\path", "--tab=one\ttwo"}, "notes", 12};
  const auto line = ToCommandLine(strategy, "C:\\Program Files\\winws2.exe");
  int argc = 0;
  auto argv = CommandLineToArgvW(rb::Utf8ToWide(line).c_str(), &argc);
  CHECK(argv);
  CHECK_EQ(argc, static_cast<int>(strategy.args.size() + 1));
  if (argv) {
    CHECK(rb::WideToUtf8(argv[0]) == "C:\\Program Files\\winws2.exe");
    for (int i = 1; i < argc && static_cast<size_t>(i) <= strategy.args.size(); ++i)
      CHECK_EQ(rb::WideToUtf8(argv[i]), strategy.args[i - 1]);
    LocalFree(argv);
  }
  std::string error;
  auto imports = ImportJson(ExportJson({strategy, strategy}), &error);
  CHECK_EQ(imports.size(), 2u);
  CHECK(error.empty());
  if (imports.size() == 2) {
    CHECK(imports[0].id != strategy.id && imports[0].id != imports[1].id);
    CHECK_EQ(imports[0].source, "import");
    CHECK_EQ(imports[0].notes, strategy.notes);
    CHECK_EQ(imports[0].created, 12);
    CHECK(imports[0].args == strategy.args);
  }
  CHECK(ImportJson(R"({"format":"rb-zapret-strategies","version":2,"strategies":[]})", &error).empty());
  CHECK(!error.empty());
}

TEST(net_zapret_history_and_rollback) {
  using Action = Record::Action;
  const auto path = rbtest::TempDir("net-zapret-history") / "history.jsonl";
  StrategyHistory history(path);
  CHECK(!history.LastGood());
  CHECK(history.Append({1, "first", "First", Action::Applied, 90, "test"}));
  CHECK(history.Append({2, "next", "Next", Action::Applied, 80, ""}));
  CHECK(history.Append({3, "next", "Next", Action::Evaluated, 60, "weak"}));
  CHECK(history.LastGood() && history.LastGood()->strategy_id == "next");
  CHECK(history.Append({4, "next", "Next", Action::RolledBack, 60, ""}));
  CHECK(history.LastGood() && history.LastGood()->strategy_id == "first");
  CHECK(history.Append({5, "next", "Next", Action::Applied, 95, "retry"}));
  CHECK(history.LastGood() && history.LastGood()->strategy_id == "next");
  CHECK(history.Append({6, "next", "Next", Action::Failed, 10, ""}));
  CHECK(history.LastGood() && history.LastGood()->strategy_id == "first");
  {
    std::ofstream torn(path, std::ios::app);
    torn << "{\"action\"";
  }
  CHECK(history.Append({7, "first", "First", Action::RolledBack, 90, "stop"}));
  CHECK(!history.LastGood());
  CHECK(history.Last(0).empty());
  auto last = history.Last(2);
  CHECK_EQ(last.size(), 2u);
  if (last.size() == 2) {
    CHECK_EQ(last[0].ts, 7);
    CHECK_EQ(last[1].ts, 6);
  }

  const std::vector<EvalSample> before{{"A", true, 60}, {"B", true, 100}};
  const std::vector<EvalSample> faster{{"A", true, 40}, {"B", true, 50}};
  const std::vector<EvalSample> missing{{"A", true, 1}, {"other", true, 1}};
  CHECK(ScoreStrategy(faster) > ScoreStrategy(before));
  CHECK(ScoreStrategy({{"A", true, 0}, {"B", false, 0}}) < ScoreStrategy(before));
  CHECK_EQ(ScoreStrategy({}), 0.0);
  CHECK(!ShouldRollback(80, 90));
  CHECK(ShouldRollback(79.99, 90));
  CHECK(ShouldRollback(missing, before));
  CHECK(!ShouldRollback(faster, before));
}
