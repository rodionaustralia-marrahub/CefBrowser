#include "ui_config.h"

#include <windows.h>

#include "common/util.h"
#include "core.h"
#include "include/cef_command_line.h"
#include "ipc.h"
#include "ui/config.h"
#include "window.h"

namespace rbapp {

namespace {

const size_t kMaxUserTemplates = 32;

std::filesystem::path Dir() { return GetPaths().profile_dir / "ui"; }

uint32_t KeyOf(bool ctrl, bool alt, bool shift, int vk) {
  return (static_cast<uint32_t>((ctrl ? 1 : 0) | (alt ? 2 : 0) | (shift ? 4 : 0)) << 16) | static_cast<uint32_t>(vk & 0xFFFF);
}

// The built-in accelerators. The layout's "hotkeys" section overrides single chords ("none" unbinds).
const std::pair<const char*, const char*> kDefaultKeys[] = {
    {"Ctrl+T", "new-tab"}, {"Ctrl+Shift+T", "reopen-tab"}, {"Ctrl+Shift+N", "new-private-tab"}, {"Ctrl+W", "close-tab"}, {"Ctrl+F4", "close-tab"},
    {"Ctrl+L", "focus-address"}, {"Alt+D", "focus-address"}, {"F6", "focus-address"}, {"Ctrl+R", "reload"}, {"F5", "reload"},
    {"Ctrl+Shift+R", "hard-reload"}, {"Shift+F5", "hard-reload"}, {"Ctrl+Tab", "next-tab"}, {"Ctrl+Shift+Tab", "prev-tab"},
    {"Ctrl+H", "history"}, {"Ctrl+J", "downloads"}, {"Ctrl+D", "bookmark"}, {"Ctrl+Shift+B", "bookmarks"}, {"Ctrl+F", "find"},
    {"Ctrl+P", "print"}, {"Ctrl+=", "zoom-in"}, {"Ctrl+-", "zoom-out"}, {"Ctrl+0", "zoom-reset"}, {"Alt+Left", "back"}, {"Alt+Right", "forward"},
    {"F11", "fullscreen"}, {"F12", "devtools"}, {"Shift+Esc", "resources"}, {"Ctrl+Shift+A", "tab-search"}, {"Ctrl+Alt+C", "customize-ui"},
    {"Ctrl+Alt+Right", "pane-next"}, {"Ctrl+Alt+Left", "pane-prev"}, {"Ctrl+Alt+PageDown", "ws-next"}, {"Ctrl+Alt+PageUp", "ws-prev"},
};

json ComponentsJson() {
  json a = json::array();
  for (auto& c : rb::ui::Components())
    a.push_back({{"id", c.id}, {"title", c.title}, {"mandatory", c.mandatory}, {"horizontalOnly", c.horizontal_only}, {"panel", c.panel}, {"multi", c.multi}});
  return a;
}

std::vector<std::string> CommandNames() {
  std::vector<std::string> v;
  for (auto& c : Commands()) v.push_back(c.name);
  return v;
}

}  // namespace

const std::vector<CommandInfo>& Commands() {
  static const std::vector<CommandInfo> list = {
      {"none", "— не назначено —"},
      {"new-tab", "Новая вкладка"}, {"new-private-tab", "Новая приватная вкладка"}, {"close-tab", "Закрыть вкладку"},
      {"reopen-tab", "Открыть закрытую вкладку"}, {"next-tab", "Следующая вкладка"}, {"prev-tab", "Предыдущая вкладка"},
      {"focus-address", "Адресная строка"}, {"back", "Назад"}, {"forward", "Вперёд"}, {"reload", "Обновить"},
      {"hard-reload", "Обновить без кэша"}, {"stop", "Остановить загрузку"}, {"home", "Домашняя страница"}, {"find", "Найти на странице"},
      {"print", "Печать"}, {"zoom-in", "Крупнее"}, {"zoom-out", "Мельче"}, {"zoom-reset", "Обычный масштаб"},
      {"fullscreen", "Полный экран"}, {"devtools", "Инструменты разработчика"}, {"history", "История"}, {"downloads", "Загрузки"},
      {"bookmark", "Добавить в закладки"}, {"bookmarks", "Закладки"}, {"settings", "Настройки"}, {"resources", "Центр ресурсов"},
      {"mediagallery", "Медиагалерея"}, {"proxyhead", "ProxyHead"}, {"network-center", "Сетевой центр"},{"about", "О браузере"}, {"tab-search", "Поиск по вкладкам"},
      {"customize-ui", "Настроить интерфейс"}, {"ui-reset", "Стандартный интерфейс"},
      {"wm-single", "Окна: одна страница"}, {"wm-split", "Окна: две рядом"}, {"wm-grid", "Окна: сетка"},
      {"wm-dwindle", "Окна: спираль"}, {"wm-master", "Окна: главная и стопка"}, {"pane-next", "Следующая область"},
      {"pane-prev", "Предыдущая область"}, {"ws-next", "Следующее пространство"}, {"ws-prev", "Предыдущее пространство"},
      {"close-window", "Выход"},
  };
  return list;
}

void UiConfig::RebuildKeys() {
  keys_.clear();
  auto bind = [&](const std::string& chord, const std::string& command) {
    rb::ui::Chord c;
    if (!rb::ui::ParseChord(chord, &c)) return;
    if (command == "none") keys_.erase(KeyOf(c.ctrl, c.alt, c.shift, c.vk));
    else keys_[KeyOf(c.ctrl, c.alt, c.shift, c.vk)] = command;
  };
  for (auto& [chord, command] : kDefaultKeys) bind(chord, command);
  if (config_.contains("hotkeys") && config_["hotkeys"].is_object())
    for (auto& [chord, command] : config_["hotkeys"].items())
      if (command.is_string()) bind(chord, command.get<std::string>());
  rb::Log("ui", "accelerators: " + std::to_string(keys_.size()));
}

bool UiConfig::Shortcut(const CefKeyEvent& e) {
  if (e.type != KEYEVENT_RAWKEYDOWN) return false;
  if (getenv("RB_KEY_TRACE")) rb::Log("ui", "key vk=" + std::to_string(e.windows_key_code) + " mod=" + std::to_string(e.modifiers));
  const bool ctrl = (e.modifiers & EVENTFLAG_CONTROL_DOWN) != 0, shift = (e.modifiers & EVENTFLAG_SHIFT_DOWN) != 0, alt = (e.modifiers & EVENTFLAG_ALT_DOWN) != 0;
  int k = e.windows_key_code;
  // Reserved, not remappable: the way out of any broken layout.
  if (ctrl && alt && shift && k == 'R') return RunCommand("ui-reset");
  if (capturing_) return false;
  if (k == VK_ADD) k = VK_OEM_PLUS;
  if (k == VK_SUBTRACT) k = VK_OEM_MINUS;
  if (k >= VK_NUMPAD0 && k <= VK_NUMPAD9) k = '0' + (k - VK_NUMPAD0);
  if (auto it = keys_.find(KeyOf(ctrl, alt, shift, k)); it != keys_.end()) return RunCommand(it->second);
  if (ctrl && !alt && !shift && k >= '1' && k <= '9') {  // Ctrl+N: N-th tab of the workspace, 9 = last
    auto& tabs = Core::Get()->tabs();
    std::vector<int64_t> ids;
    for (auto& t : tabs.tabs())
      if (t->ws == tabs.ws().id && !t->closing) ids.push_back(t->id);
    size_t i = k == '9' ? ids.size() - 1 : static_cast<size_t>(k - '1');
    if (i < ids.size()) tabs.Activate(ids[i]);
    return true;
  }
  return false;
}

void UiConfig::Apply(const json& before) {
  RebuildKeys();
  // The wm section of a layout is a starting point for the current workspace: applied when it
  // changes (template switch), not on every edit of something else.
  if (!before.is_object() || before.value("wm", json::object()) != config_.value("wm", json::object())) Core::Get()->tabs().SetWm(config_.value("wm", json::object()));
  Core::Get()->Emit("ui.config", {{"config", config_}});
}

json UiConfig::Set(const json& cfg, std::vector<std::string>* issues) {
  json before = config_;
  config_ = rb::ui::Sanitize(cfg, CommandNames(), issues);
  std::string text = config_.dump(1);
  auto dir = Dir();
  Core::Get()->PostStore([dir, text] {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    rb::WriteFileAtomic(dir / "layout.json", text);
  });
  Apply(before);
  return config_;
}

void UiConfig::Reset() {
  std::vector<std::string> issues;
  Set(rb::ui::DefaultConfig(), &issues);
  Core::Get()->tabs().SetWm({{"mode", "single"}});
  rb::Log("ui", "layout reset to the built-in default");
  Core::Get()->Emit("toast", {{"text", "Интерфейс возвращён к стандартному"}});
}

json UiConfig::Payload(const std::vector<std::string>& issues) {
  json commands = json::array();
  for (auto& c : Commands()) commands.push_back({{"name", c.name}, {"title", c.title}});
  json keys = json::object();
  for (auto& [chord, command] : kDefaultKeys) keys[chord] = command;
  return {{"config", config_}, {"issues", issues}, {"components", ComponentsJson()}, {"commands", commands}, {"defaultHotkeys", keys},
          {"templates", rb::ui::BuiltinTemplates()}, {"userTemplates", user_templates_}, {"builtin", config_ == rb::ui::DefaultConfig()}};
}

void UiConfig::Start(Ipc* ipc) {
  const bool reset = CefCommandLine::GetGlobalCommandLine()->HasSwitch("rb-reset-ui");
  auto text = reset ? std::nullopt : rb::ReadFile(Dir() / "layout.json");
  config_ = text ? rb::ui::SanitizeText(*text, CommandNames(), &load_issues_) : rb::ui::DefaultConfig();
  if (reset) rb::Log("ui", "--rb-reset-ui: stored layout ignored");
  for (auto& i : load_issues_) rb::Log("ui", "layout corrected: " + i);
  if (auto t = rb::ReadFile(Dir() / "templates.json")) {
    json j = json::parse(*t, nullptr, false);
    if (j.is_array())
      for (auto& x : j) {
        std::vector<std::string> ignored;
        if (user_templates_.size() < kMaxUserTemplates) user_templates_.push_back(rb::ui::Sanitize(x, CommandNames(), &ignored));
      }
  }
  RebuildKeys();
  Core::Get()->tabs().SetWm({{"gap", config_["wm"].value("gap", 6)}, {"headers", config_["wm"].value("headers", true)}});

  auto save_templates = [this] {
    std::string text = json(user_templates_).dump(1);
    auto dir = Dir();
    Core::Get()->PostStore([dir, text] {
      std::error_code ec;
      std::filesystem::create_directories(dir, ec);
      rb::WriteFileAtomic(dir / "templates.json", text);
    });
  };

  ipc->On("ui.config.get", [this](const Call& c) { c.Ok(Payload(load_issues_)); });
  ipc->On("ui.config.set", [this](const Call& c) {
    std::vector<std::string> issues;
    json cfg = Set(c.args.value("config", json::object()), &issues);
    load_issues_.clear();
    c.Ok({{"config", cfg}, {"issues", issues}});
  });
  ipc->On("ui.config.reset", [this](const Call& c) {
    Reset();
    load_issues_.clear();
    c.Ok({{"config", config_}});
  });
  // Validation without applying: preview of an import, clipboard export, tests.
  ipc->On("ui.config.importText", [](const Call& c) {
    std::vector<std::string> issues;
    json cfg = rb::ui::SanitizeText(c.args.value("text", ""), CommandNames(), &issues);
    c.Ok({{"config", cfg}, {"issues", issues}});
  });
  ipc->On("ui.config.exportText", [this](const Call& c) {
    std::vector<std::string> issues;
    c.Ok({{"text", rb::ui::Sanitize(c.args.contains("config") ? c.args["config"] : config_, CommandNames(), &issues).dump(2)}});
  });
  ipc->On("ui.config.export", [this](const Call& c) {
    std::vector<std::string> issues;
    json cfg = rb::ui::Sanitize(c.args.contains("config") ? c.args["config"] : config_, CommandNames(), &issues);
    std::string text = cfg.dump(2), name = cfg.value("name", "layout") + ".rb-layout.json";
    RunFileDialog(c.browser, FILE_DIALOG_SAVE, "Экспорт интерфейса", name, [c, text](const std::vector<CefString>& paths) {
      if (paths.empty()) return c.Ok({{"cancelled", true}});
      std::filesystem::path path(paths[0].ToWString());
      Core::Get()->PostStore([c, path, text] {
        bool ok = rb::WriteFileAtomic(path, text);
        PostUI([c, ok, path] {
          if (ok) c.Ok({{"path", rb::WideToUtf8(path.wstring())}});
          else c.Fail("не удалось записать файл");
        });
      });
    });
  });
  ipc->On("ui.config.import", [](const Call& c) {
    RunFileDialog(c.browser, FILE_DIALOG_OPEN, "Импорт интерфейса", "", [c](const std::vector<CefString>& paths) {
      if (paths.empty()) return c.Ok({{"cancelled", true}});
      std::filesystem::path path(paths[0].ToWString());
      Core::Get()->PostStore([c, path] {
        std::error_code ec;
        auto size = std::filesystem::file_size(path, ec);
        auto text = !ec && size <= 256 * 1024 ? rb::ReadFile(path) : std::nullopt;
        PostUI([c, text] {
          if (!text) return c.Fail("файл не прочитан или больше 256 КБ");
          std::vector<std::string> issues;
          json cfg = rb::ui::SanitizeText(*text, CommandNames(), &issues);
          c.Ok({{"config", cfg}, {"issues", issues}});
        });
      });
    });
  });
  ipc->On("ui.templates.get", [this](const Call& c) { c.Ok({{"templates", rb::ui::BuiltinTemplates()}, {"userTemplates", user_templates_}}); });
  ipc->On("ui.templates.put", [this, save_templates](const Call& c) {
    std::vector<std::string> issues;
    json cfg = rb::ui::Sanitize(c.args.value("config", json::object()), CommandNames(), &issues);
    std::string name = cfg.value("name", "");
    for (auto& b : rb::ui::BuiltinTemplates())
      if (b.value("name", "") == name) return c.Fail("это имя занято встроенным шаблоном");
    auto it = std::find_if(user_templates_.begin(), user_templates_.end(), [&](const json& t) { return t.value("name", "") == name; });
    if (it != user_templates_.end()) *it = cfg;
    else if (user_templates_.size() >= kMaxUserTemplates) return c.Fail("слишком много шаблонов");
    else user_templates_.push_back(cfg);
    save_templates();
    c.Ok({{"userTemplates", user_templates_}, {"issues", issues}});
  });
  ipc->On("ui.templates.remove", [this, save_templates](const Call& c) {
    std::string name = c.args.value("name", "");
    user_templates_.erase(std::remove_if(user_templates_.begin(), user_templates_.end(), [&](const json& t) { return t.value("name", "") == name; }), user_templates_.end());
    save_templates();
    c.Ok({{"userTemplates", user_templates_}});
  });
  ipc->On("ui.hotkeys.capture", [this](const Call& c) {
    if (c.tab_id) return c.Fail("forbidden");
    capturing_ = c.args.value("on", false);
    c.Ok();
  });
  ipc->On("ui.viewport", [](const Call& c) {
    // Only the shell document decides where pages go, not an internal page opened in a tab.
    if (c.tab_id) return c.Fail("forbidden");
    if (auto* w = Core::Get()->window()) w->SetViewport(c.args);
    c.Ok();
  });
}

}  // namespace rbapp
