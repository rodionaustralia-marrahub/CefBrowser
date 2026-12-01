#include "test.h"
#include "ui/config.h"

#include <algorithm>
#include <limits>
#include <set>

using namespace rb::ui;
namespace {
json Bar(std::string_view id, json::initializer_list_t items = {}) {
  return {{"id", id}, {"kind", "bar"}, {"autohide", false}, {"items", json::array(items)}};
}

size_t Count(const json& config, std::string_view id) {
  size_t count = 0;
  const json component = id;
  for (const auto& zone : config.at("zones")) {
    for (const auto& entry : zone) {
      if (entry.at("kind") == "panel") {
        if (entry.at("component") == component) ++count;
      } else {
        const auto& items = entry.at("items");
        count += static_cast<size_t>(std::count(items.begin(), items.end(), component));
      }
    }
  }
  return count;
}

void CheckStable(const json& config, const std::vector<std::string>& commands = {}) {
  std::vector<std::string> issues;
  CHECK_EQ(Sanitize(config, commands, &issues).dump(), config.dump());
  CHECK(issues.empty());
}
}

TEST(ui_config_default) {
  const auto config = DefaultConfig();
  CHECK_EQ(config.at("format"), "rb-ui-layout");
  CHECK_EQ(config.at("version"), 1);
  CHECK_EQ(config.at("name"), "Minimal");
  CHECK_EQ(config.at("zones").at("top"),
           json::array({Bar("main", {"tabs", "newtab", "flex", "window-controls"}),
                        Bar("nav", {"back", "forward", "reload", "address", "menu"})}));
  CHECK(config.at("hotkeys").is_object() && config.at("hotkeys").empty());
  CheckStable(config);
  std::vector<std::string> issues;
  CHECK_EQ(SanitizeText(config.dump(), {}, &issues), config);
  CHECK(issues.empty());
}

TEST(ui_config_builtin_templates) {
  const std::vector<std::string> names = {
      "Minimal", "Classic", "Vertical", "Network Studio", "Window Manager", "Immersive"};
  const auto& templates = BuiltinTemplates();
  CHECK_EQ(templates.size(), names.size());
  if (templates.size() != names.size()) return;
  CHECK_EQ(templates.front(), DefaultConfig());
  for (size_t i = 0; i < templates.size(); ++i) {
    CHECK_EQ(templates[i].at("name"), names[i]);
    CHECK(templates[i].at("hotkeys").is_object() && templates[i].at("hotkeys").empty());
    CheckStable(templates[i]);
  }
  CHECK_EQ(templates[1].at("zones").at("bottom").at(0).at("items"),
           json::array({"status", "flex", "net", "mem"}));
  CHECK_EQ(templates[2].at("zones").at("left").at(0).at("size"), 240);
  CHECK_EQ(templates[3].at("theme").at("mode"), "dark");
  CHECK_EQ(templates[3].at("zones").at("right").at(0).at("component"), "monitor");
  CHECK_EQ(templates[4].at("wm").at("mode"), "dwindle");
  CHECK_EQ(templates[5].at("zones").at("top").at(0).at("autohide"), true);
  CHECK_EQ(templates[5].at("theme").at("radius"), 0);
}

TEST(ui_config_component_registry) {
  CHECK_EQ(Components().size(), 34u);
  std::set<std::string_view> ids;
  for (const auto& component : Components()) {
    CHECK(ids.insert(component.id).second);
    CHECK(FindComponent(component.id) == &component);
    CHECK(*component.title);
  }
  CHECK(!FindComponent("missing"));
  CHECK(FindComponent("address")->mandatory && FindComponent("address")->horizontal_only);
  CHECK(FindComponent("status")->horizontal_only && !FindComponent("status")->mandatory);
  CHECK(FindComponent("monitor")->panel && !FindComponent("monitor")->multi);
  for (const auto* id : {"separator", "spacer", "flex"}) CHECK(FindComponent(id)->multi);
}

TEST(ui_config_garbage_and_import_limits) {
  const auto expected = DefaultConfig();
  for (const auto& input : {json(), json::array({1, "bar"}), json(42), json("layout"),
                           json::object(),
                           json{{"name", 7}, {"zones", false}, {"tabs", "tabs"},
                                {"wm", 42}, {"theme", json::array()}, {"hotkeys", true}}}) {
    std::vector<std::string> issues{"предыдущая запись"};
    CHECK_EQ(Sanitize(input, {}, &issues), expected);
    CHECK_EQ(issues.front(), "предыдущая запись");
    CHECK(issues.size() > 1);
  }
  for (const std::string text : {"{", "[null]", "1e999"}) {
    std::vector<std::string> issues;
    CHECK_EQ(SanitizeText(text, {}, &issues), expected);
    CHECK_EQ(issues.size(), 1u);
  }
  auto text = expected.dump();
  text.resize(256 * 1024, ' ');
  std::vector<std::string> issues;
  CHECK_EQ(SanitizeText(text, {}, &issues), expected);
  CHECK(issues.empty());
  text.resize(1024 * 1024, ' ');
  CHECK_EQ(SanitizeText(text, {}, &issues), expected);
  CHECK_EQ(issues.size(), 1u);
  text = BuiltinTemplates().back().dump();
  text += '\0';
  text += "garbage";
  CHECK_EQ(SanitizeText(text, {}, &issues), expected);
  CHECK_EQ(issues.size(), 2u);
}

TEST(ui_config_name_cleanup) {
  auto config = DefaultConfig();
  std::string name;
  for (int i = 0; i < 48; ++i) name += "Я";
  config["name"] = "  " + name + "ю\t ";
  CHECK_EQ(Sanitize(config, {}, nullptr).at("name"), name);
  config["name"] = " \nМо\rй\t стиль ";
  const auto cleaned = Sanitize(config, {}, nullptr);
  CHECK_EQ(cleaned.at("name"), "Мой стиль");
  CheckStable(cleaned);
  config["name"] = " \t\r\n ";
  CHECK_EQ(Sanitize(config, {}, nullptr).at("name"), "Minimal");
  config["name"] = std::string(47, 'a') + "😀😀";
  CHECK_EQ(Sanitize(config, {}, nullptr).at("name"), std::string(47, 'a') + "😀");
}

TEST(ui_config_mandatory_components) {
  for (const auto* id : {"address", "tabs", "menu", "window-controls"}) {
    auto config = DefaultConfig();
    for (auto& bar : config["zones"]["top"]) {
      auto& items = bar["items"];
      items.erase(std::remove(items.begin(), items.end(), id), items.end());
    }
    std::vector<std::string> issues;
    const auto fixed = Sanitize(config, {}, &issues);
    CHECK_EQ(Count(fixed, id), 1u);
    CHECK_EQ(fixed.at("zones").at("top").at(0).at("items").back(), id);
    CHECK_EQ(issues.size(), 1u);
    CheckStable(fixed);
  }
  auto config = DefaultConfig();
  config["zones"]["top"] = json::array();
  const auto fixed = Sanitize(config, {}, nullptr);
  CHECK_EQ(fixed.at("zones").at("top").at(0).at("items"),
           json::array({"address", "tabs", "menu", "window-controls"}));
  CheckStable(fixed);
}

TEST(ui_config_horizontal_items_move) {
  auto config = DefaultConfig();
  auto& top = config["zones"]["top"];
  auto& nav = top[1]["items"];
  nav.erase(std::find(nav.begin(), nav.end(), "address"));
  config["zones"]["left"].push_back(Bar("left", {"address", "status", "history"}));
  config["zones"]["left"][0]["size"] = 220;
  std::vector<std::string> issues;
  const auto fixed = Sanitize(config, {}, &issues);
  CHECK_EQ(fixed.at("zones").at("top").at(0).at("items"),
           json::array({"tabs", "newtab", "flex", "window-controls", "address", "status"}));
  CHECK_EQ(fixed.at("zones").at("left").at(0).at("items"), json::array({"history"}));
  CHECK_EQ(issues.size(), 2u);
  CheckStable(fixed);
}

TEST(ui_config_drops_unknown_and_duplicates) {
  auto config = DefaultConfig();
  auto& zones = config["zones"];
  config["extra"] = true;
  zones["side"] = json::array({Bar("side")});
  zones["top"][0]["extra"] = true;
  zones["top"].push_back(Bar("", {"tabs", "bogus", "monitor", "flex", "flex", 42}));
  zones["top"].push_back(Bar("bar-1", {"bookmarks"}));
  zones["top"].push_back({{"id", "unknown"}, {"kind", "unknown"}});
  zones["top"].push_back({{"id", "wrong-panel"}, {"kind", "panel"}, {"component", "home"}});
  zones["bottom"].push_back(Bar("main"));
  const json panel = {{"kind", "panel"}, {"autohide", false}, {"component", "monitor"}, {"size", 240}};
  zones["right"] = json::array({panel, panel});
  std::vector<std::string> issues;
  const auto fixed = Sanitize(config, {}, &issues);
  const auto& result = fixed.at("zones");
  CHECK(!fixed.contains("extra") && !result.contains("side"));
  CHECK(!result.at("top").at(0).contains("extra"));
  CHECK_EQ(result.at("top").size(), 4u);
  CHECK_EQ(result.at("top").at(2).at("id"), "bar-2");
  CHECK_EQ(result.at("top").at(2).at("items"), json::array({"flex", "flex"}));
  CHECK_EQ(result.at("top").at(3).at("id"), "bar-1");
  CHECK_EQ(result.at("bottom").at(0).at("id"), "bar-3");
  CHECK(result.at("bottom").at(0).at("items").empty());
  CHECK_EQ(result.at("right").at(0).at("id"), "bar-4");
  CHECK_EQ(Count(fixed, "monitor"), 1u);
  CHECK_EQ(Count(fixed, "tabs"), 1u);
  CHECK_EQ(issues.size(), 13u);
  CheckStable(fixed);
}

TEST(ui_config_clamps_and_defaults) {
  auto config = DefaultConfig();
  config["zones"]["top"][0]["size"] = 400;
  config["zones"]["left"] = json::array({Bar("small"), Bar("large"), Bar("default")});
  config["zones"]["left"][0]["size"] = -1;
  config["zones"]["left"][1]["size"] = (std::numeric_limits<unsigned long long>::max)();
  config["zones"]["right"].push_back(
      {{"id", "monitor"}, {"kind", "panel"}, {"component", "monitor"}, {"size", 999}});
  config["zones"]["right"].push_back(
      {{"id", "tablist"}, {"kind", "panel"}, {"component", "tablist"}, {"size", 10}});
  config["zones"]["right"].push_back(
      {{"id", "history"}, {"kind", "panel"}, {"component", "history-panel"}});
  config["tabs"] = {{"width", -1}, {"showClose", "false"}, {"labels", false}};
  config["wm"] = {{"mode", "split"}, {"ratio", 10}, {"gap", -1}, {"headers", false}};
  config["theme"].update({{"accent", "#12g456"}, {"font", "bad;font"}, {"fontSize", 1},
                          {"radius", 20}, {"opacity", 0.1}, {"animations", false}});
  std::vector<std::string> issues;
  const auto fixed = Sanitize(config, {}, &issues);
  const auto& zones = fixed.at("zones");
  CHECK(!zones.at("top").at(0).contains("size"));
  CHECK_EQ(zones.at("left").at(0).at("size"), 40);
  CHECK_EQ(zones.at("left").at(1).at("size"), 480);
  CHECK_EQ(zones.at("left").at(2).at("size"), 220);
  CHECK_EQ(zones.at("right").at(0).at("size"), 640);
  CHECK_EQ(zones.at("right").at(1).at("size"), 160);
  CHECK_EQ(zones.at("right").at(2).at("size"), 240);
  CHECK_EQ(zones.at("right").at(0).at("autohide"), false);
  CHECK_EQ(fixed.at("tabs"), (json{{"width", 120}, {"showClose", true}, {"labels", false}}));
  CHECK_EQ(fixed.at("wm"), (json{{"mode", "split"}, {"ratio", 0.8}, {"gap", 0}, {"headers", false}}));
  const auto& theme = fixed.at("theme");
  CHECK_EQ(theme.at("accent"), "#245ab7");
  CHECK_EQ(theme.at("font"), "Segoe UI");
  CHECK_EQ(theme.at("fontSize"), 10);
  CHECK_EQ(theme.at("radius"), 16);
  CHECK_EQ(theme.at("opacity"), 0.6);
  CHECK_EQ(theme.at("animations"), false);
  CHECK(!issues.empty());
  CheckStable(fixed);
}

TEST(ui_config_zone_and_item_caps_preserve_required_components) {
  auto config = DefaultConfig();
  auto& zones = config["zones"];
  zones["top"] = json::array({Bar("packed")});
  auto& items = zones["top"][0]["items"];
  for (int i = 0; i < 45; ++i) items.push_back("flex");
  zones["left"].push_back(Bar("left", {"address", "status"}));
  for (int i = 0; i < 8; ++i) zones["bottom"].push_back(Bar("bottom-" + std::to_string(i)));
  const auto fixed = Sanitize(config, {}, nullptr);
  CHECK_EQ(fixed.at("zones").at("bottom").size(), 6u);
  const auto& repaired = fixed.at("zones").at("top").at(0).at("items");
  CHECK_EQ(repaired.size(), 40u);
  CHECK_EQ(repaired.at(35), "address");
  CHECK_EQ(repaired.at(36), "status");
  CHECK_EQ(repaired.at(37), "tabs");
  CHECK_EQ(repaired.at(38), "menu");
  CHECK_EQ(repaired.at(39), "window-controls");
  CheckStable(fixed);
}

TEST(ui_config_color_contrast) {
  auto config = DefaultConfig();
  config["theme"]["colors"] = {
      {"light", {{"panel", "#202b3b"}, {"surface", "#123456"}}},
      {"dark", {{"chrome", "#000000"}, {"text", "#FFFFFF"}, {"line", "#123"},
                {"muted", 12}, {"extra", "#323232"}}},
      {"system", {{"line", "#123456"}}},
  };
  std::vector<std::string> issues;
  const auto fixed = Sanitize(config, {}, &issues);
  CHECK_EQ(fixed.at("theme").at("colors"),
           (json{{"dark", {{"chrome", "#000000"}, {"text", "#FFFFFF"}}}}));
  CHECK_EQ(issues.size(), 5u);
  CheckStable(fixed);

  config["theme"]["colors"] = {{"dark", {{"chrome", "#e7eaf0"}}}};
  CHECK_EQ(Sanitize(config, {}, nullptr).at("theme").at("colors"), json::object());
}

TEST(ui_config_hotkey_validation) {
  const std::vector<std::string> commands{"new-tab", "fullscreen"};
  auto config = DefaultConfig();
  config["hotkeys"] = {{"aLT+SHIFT+r", "new-tab"}, {"ALT+ctrl+SHIFT+r", "new-tab"},
                       {"Ctrl+Alt+Shift+R", "new-tab"}, {"Shift+R", "new-tab"},
                       {"R", "new-tab"}, {"F13", "new-tab"},
                       {"f11", "fullscreen"}, {"Ctrl+Tab", 1}, {"Ctrl++T", "new-tab"},
                       {"Ctrl+Y", "missing"}, {"Ctrl+T", "new-tab"}, {"ctrl+t", "fullscreen"}};
  std::vector<std::string> issues;
  const auto fixed = Sanitize(config, commands, &issues);
  CHECK_EQ(fixed.at("hotkeys"),
           (json{{"Alt+Shift+R", "new-tab"}, {"Ctrl+T", "new-tab"}, {"F11", "fullscreen"}}));
  CHECK_EQ(issues.size(), 11u);
  CheckStable(fixed, commands);
}

TEST(ui_config_hotkey_limit) {
  auto config = DefaultConfig();
  for (const auto* modifiers : {"Ctrl+", "Alt+", "Ctrl+Alt+", "Alt+Shift+"}) {
    for (char key : std::string_view("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"))
      config["hotkeys"][std::string(modifiers) + key] = "new-tab";
  }
  std::vector<std::string> issues;
  const auto fixed = Sanitize(config, {"new-tab"}, &issues);
  CHECK_EQ(fixed.at("hotkeys").size(), 128u);
  CHECK_EQ(issues.size(), 16u);
  CheckStable(fixed, {"new-tab"});
}

TEST(ui_config_chord_round_trip) {
  constexpr struct { const char* text; int vk; } examples[] = {
      {"Ctrl+Shift+T", 0x54}, {"F11", 0x7a}, {"Alt+Left", 0x25}, {"Ctrl+Tab", 0x09},
      {"Ctrl+1", 0x31}, {"Ctrl+=", 0xbb}, {"Ctrl+Alt+Shift+R", 0x52}, {"Ctrl+-", 0xbd},
      {"Ctrl+Alt+PageUp", 0x21}, {"Alt+Enter", 0x0d}, {"Shift+Escape", 0x1b},
      {"Ctrl+Space", 0x20}, {"Alt+F4", 0x73}, {"Ctrl+Shift+F12", 0x7b},
  };
  for (const auto& example : examples) {
    Chord chord;
    CHECK(ParseChord(example.text, &chord));
    CHECK_EQ(chord.vk, example.vk);
    CHECK_EQ(ChordToString(chord), example.text);
  }
  Chord chord;
  CHECK(ParseChord(" shift + alt + ctrl + x ", &chord));
  CHECK(chord.ctrl && chord.alt && chord.shift);
  CHECK_EQ(ChordToString(chord), "Ctrl+Alt+Shift+X");
  for (const auto* invalid : {"", "Ctrl", "Ctrl+", "Ctrl++T", "Ctrl+Ctrl+T", "T+Ctrl",
                              "Alt+F0", "Ctrl+F25", "Ctrl+F01", "Ctrl+Shift+?"})
    CHECK(!ParseChord(invalid, &chord));
  CHECK_EQ(chord.vk, 'X');
  CHECK(ChordToString({}).empty());
}
