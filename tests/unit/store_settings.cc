#include "test.h"

#include "common/util.h"
#include "store/settings.h"

#include <limits>

using rb::store::Settings;
using nlohmann::json;

TEST(store_settings_defaults_and_dump_metadata) {
  Settings settings;
  CHECK(settings.Open(rbtest::TempDir("store_settings_defaults")));
  CHECK_EQ(settings.Get<std::string>("ui.theme"), "system");
  CHECK_EQ(settings.Get<std::string>("ui.accent"), "#3d7eff");
  CHECK(settings.Get<bool>("ui.restore_session"));
  CHECK_EQ(settings.Get<int>("mem.freeze_after_sec"), 120);
  CHECK_EQ(settings.Get<int>("cache.max_disk_mb"), 8192);
  CHECK_EQ(settings.Get<std::string>("media.buffer_mode"), "adaptive");
  CHECK_EQ(settings.Get<std::string>("net.dns.mode"), "system");
  CHECK_EQ(settings.Get<std::string>("update.manifest_url"), "");
  CHECK(!settings.Get<bool>("downloads.ask_where"));
  CHECK_EQ(settings.Get<int>("mem.enabled"), 0);
  CHECK_EQ(settings.Get<std::string>("unknown"), "");
  const auto dump = settings.Dump();
  CHECK_EQ(dump.size(), 33u);
  const auto& theme = dump.at("ui.theme");
  CHECK_EQ(theme.at("value"), json("system"));
  const auto& metadata = theme.at("metadata");
  CHECK_EQ(metadata.at("type"), json("enum"));
  CHECK_EQ(metadata.at("default"), json("system"));
  CHECK_EQ(metadata.at("enum"), json::array({"system", "light", "dark"}));
  CHECK(!metadata.at("description").get<std::string>().empty());
  CHECK(metadata.at("min").is_null() && metadata.at("max").is_null());
  const auto& freeze = dump.at("mem.freeze_after_sec").at("metadata");
  CHECK_EQ(freeze.at("min"), json(10));
  CHECK_EQ(freeze.at("max"), json(86400));
  for (const auto& entry : dump) {
    CHECK_EQ(entry.at("value"), entry.at("metadata").at("default"));
  }
}

TEST(store_settings_type_range_enum_and_format_validation) {
  Settings settings;
  const auto dir = rbtest::TempDir("store_settings_validation");
  CHECK(settings.Open(dir));
  std::string err;
  const auto reject = [&](std::string_view path, const json& value) {
    CHECK(!settings.Set(path, value, &err));
    CHECK(!err.empty());
  };
  reject("mem.enabled", 1);
  reject("mem.freeze_after_sec", 10.0);
  reject("mem.freeze_after_sec", -1);
  reject("mem.freeze_after_sec", 86401);
  reject("mem.freeze_after_sec", std::numeric_limits<uint64_t>::max());
  reject("ui.theme", "blue");
  reject("ui.accent", "#01abGf");
  reject("ui.accent", "#abc");
  reject("ui.search_template", "https://example.invalid/search?q=");
  reject("net.probe_targets", "http://example.invalid/a");
  reject("net.probe_targets", "https://example.invalid/,");
  reject("downloads.ask_where.extra", true);
  CHECK(!std::filesystem::exists(dir / "settings.json"));
  CHECK(settings.Set("ui.accent", "#02a4FF", &err));
  CHECK(err.empty());
  CHECK(settings.Set("mem.freeze_after_sec", 10));
  CHECK(settings.Set("mem.discard_after_sec", 604800));
  CHECK(settings.Set("ui.search_template", "https://example.invalid/search?q=%s"));
  CHECK(settings.Set("net.probe_targets", "https://example.invalid/a, https://example.invalid/b"));
  Settings reopened;
  CHECK(reopened.Open(dir));
  CHECK_EQ(reopened.Get<std::string>("ui.accent"), "#02a4FF");
  CHECK_EQ(reopened.Get<int>("mem.freeze_after_sec"), 10);
  CHECK_EQ(reopened.Get<int>("mem.discard_after_sec"), 604800);
  CHECK_EQ(reopened.Get<std::string>("ui.search_template"), "https://example.invalid/search?q=%s");
}

TEST(store_settings_observers_once_per_change_and_reentrant) {
  Settings settings;
  CHECK(settings.Open(rbtest::TempDir("store_settings_observers")));
  int ui_count = 0, all_count = 0, partial_count = 0;
  const auto ui = settings.Subscribe("ui.", [&](std::string_view path, const json& value) {
    ++ui_count;
    CHECK_EQ(path, "ui.theme");
    CHECK_EQ(settings.Get<std::string>("ui.theme"), value.get<std::string>());
  });
  const auto partial = settings.Subscribe("ui.the", [&](std::string_view, const json&) {
    ++partial_count;
  });
  const auto all = settings.Subscribe("", [&](std::string_view path, const json&) {
    ++all_count;
    if (path == "ui.theme") CHECK(settings.Set("mem.enabled", false));
  });
  CHECK(ui && all && partial);
  CHECK(settings.Set("ui.theme", "system"));
  CHECK(settings.Set("ui.theme", "dark"));
  CHECK(settings.Set("ui.theme", "dark"));
  CHECK(!settings.Set("ui.theme", "invalid"));
  CHECK_EQ(ui_count, 1);
  CHECK_EQ(all_count, 2);
  CHECK_EQ(partial_count, 0);
  settings.Unsubscribe(ui);
  settings.Unsubscribe(all);
  CHECK(settings.Set("ui.theme", "light"));
  CHECK_EQ(ui_count, 1);
  CHECK_EQ(all_count, 2);
}

TEST(store_settings_corrupt_recovery_and_invalid_fields) {
  const auto dir = rbtest::TempDir("store_settings_corrupt");
  const auto file = dir / "settings.json";
  CHECK(rb::WriteFileAtomic(file, "{malformed"));
  std::string err;
  Settings settings;
  CHECK(settings.Open(dir, &err));
  CHECK(!err.empty());
  CHECK(!std::filesystem::exists(file));
  CHECK_EQ(rb::ReadFile(dir / "settings.json.bad").value(), "{malformed");
  CHECK_EQ(settings.Get<std::string>("ui.theme"), "system");
  CHECK(rb::WriteFileAtomic(file, "[]"));
  CHECK(settings.Open(dir));
  CHECK_EQ(rb::ReadFile(dir / "settings.json.bad").value(), "{malformed");
  CHECK_EQ(rb::ReadFile(dir / "settings.json.bad.1").value(), "[]");
  CHECK(rb::WriteFileAtomic(file, R"({"ui":{"theme":42,"tab_layout":"vertical"},"net":{"dns":1},"future":4})"));
  CHECK(settings.Open(dir));
  CHECK_EQ(settings.Get<std::string>("ui.theme"), "system");
  CHECK_EQ(settings.Get<std::string>("ui.tab_layout"), "vertical");
  CHECK_EQ(settings.Get<std::string>("net.dns.mode"), "system");
  CHECK(settings.Set("net.dns.mode", "doh"));
  CHECK_EQ(settings.Get<std::string>("net.dns.mode"), "doh");
  CHECK_EQ(json::parse(rb::ReadFile(file).value()).at("future"), json(4));
}

TEST(store_settings_save_failure_preserves_value_and_suppresses_observers) {
  const auto dir = rbtest::TempDir("store_settings_save_failure");
  Settings settings;
  CHECK(settings.Open(dir));
  CHECK(settings.Set("ui.theme", "light"));
  int calls = 0;
  CHECK(settings.Subscribe("ui", [&](std::string_view, const json&) { ++calls; }));
  CHECK(std::filesystem::create_directory(dir / "settings.json.tmp"));
  std::string err;
  CHECK(!settings.Set("ui.theme", "dark", &err));
  CHECK(!err.empty());
  CHECK_EQ(settings.Get<std::string>("ui.theme"), "light");
  CHECK_EQ(calls, 0);
  Settings reopened;
  CHECK(reopened.Open(dir));
  CHECK_EQ(reopened.Get<std::string>("ui.theme"), "light");
}
