#include "ui/config.h"

#include "common/util.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <set>

namespace rb::ui {
namespace {
using Issues = std::vector<std::string>;
constexpr std::string_view kZones[] = {"top", "bottom", "left", "right"};
constexpr std::string_view kMandatory[] = {"address", "tabs", "menu", "window-controls"};
constexpr size_t kMaxEntries = 6, kMaxItems = 40, kMaxHotkeys = 128;
constexpr size_t kMaxText = 256 * 1024;

void Issue(Issues* issues, std::string_view path, std::string_view message) {
  if (issues) issues->push_back(std::string(path) + " — " + std::string(message));
}

const json* Field(const json& object, std::string_view key) {
  auto it = object.find(key);
  return it == object.end() ? nullptr : &*it;
}

std::string_view String(const json* value) {
  return value && value->is_string() ? std::string_view(value->get_ref<const std::string&>())
                                     : std::string_view{};
}

void DropUnknown(const json& object, std::string_view path,
                 std::initializer_list<std::string_view> fields, Issues* issues) {
  for (auto it = object.begin(); it != object.end(); ++it) {
    if (std::find(fields.begin(), fields.end(), it.key()) == fields.end())
      Issue(issues, path, "удалено неизвестное поле");
  }
}

const json* Section(const json& input, std::string_view key, Issues* issues) {
  const auto* value = Field(input, key);
  if (value && value->is_object()) return value;
  Issue(issues, key, "восстановлен раздел по умолчанию");
  return nullptr;
}

bool Boolean(const json& input, std::string_view key, bool fallback, Issues* issues) {
  const auto* value = Field(input, key);
  if (value && value->is_boolean()) return value->get<bool>();
  Issue(issues, key, "восстановлено логическое значение по умолчанию");
  return fallback;
}

template <typename T>
T Number(const json& input, std::string_view key, T fallback, T low, T high, Issues* issues) {
  const auto* value = Field(input, key);
  if (value && value->is_number()) {
    const auto number = value->get<double>();
    if (std::isfinite(number)) {
      const auto result = static_cast<T>(
          std::clamp(number, static_cast<double>(low), static_cast<double>(high)));
      if (static_cast<double>(result) != number) Issue(issues, key, "скорректировано число");
      return result;
    }
  }
  Issue(issues, key, "восстановлено число по умолчанию");
  return fallback;
}

void Choice(const json& input, json& output, std::string_view key,
            std::initializer_list<std::string_view> choices, Issues* issues) {
  const auto value = String(Field(input, key));
  if (std::find(choices.begin(), choices.end(), value) != choices.end())
    output.at(key) = value;
  else
    Issue(issues, key, "восстановлено значение по умолчанию");
}

bool IsSpace(wchar_t c) {
  WORD type = 0;
  return GetStringTypeW(CT_CTYPE1, &c, 1, &type) && (type & C1_SPACE);
}

std::string CleanName(std::string_view name) {
  auto wide = rb::Utf8ToWide(name);
  std::erase_if(wide, [](wchar_t c) { return c < 0x20 || (c >= 0x7f && c <= 0x9f); });
  const auto first = std::find_if_not(wide.begin(), wide.end(), IsSpace);
  auto last = first;
  for (int count = 0; last != wide.end() && count < 48; ++count, ++last) {
    // Preserve the second half of a UTF-16 surrogate pair at the length limit.
    if (*last >= 0xd800 && *last <= 0xdbff) ++last;
  }
  while (last != first && IsSpace(last[-1])) --last;
  return rb::WideToUtf8(std::wstring_view(first, last));
}

bool ValidFont(std::string_view font) {
  const auto wide = rb::Utf8ToWide(font);
  if (wide.empty() || wide.size() > 40) return false;
  WORD types[40]{};
  if (!GetStringTypeW(CT_CTYPE1, wide.data(), static_cast<int>(wide.size()), types)) return false;
  for (size_t i = 0; i < wide.size(); ++i) {
    const auto c = wide[i];
    if (c != L' ' && c != L'-' && c != L'_' && !(types[i] & (C1_ALPHA | C1_DIGIT))) return false;
  }
  return true;
}

int HexDigit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

bool ValidColor(std::string_view value) {
  return value.size() == 7 && value.front() == '#' &&
         std::all_of(value.begin() + 1, value.end(), [](char c) { return HexDigit(c) >= 0; });
}

double Luminance(std::string_view color) {
  const auto channel = [color](size_t offset) {
    const double s = (16 * HexDigit(color[offset]) + HexDigit(color[offset + 1])) / 255.0;
    return s <= 0.04045 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4);
  };
  return 0.2126 * channel(1) + 0.7152 * channel(3) + 0.0722 * channel(5);
}

double Contrast(std::string_view first, std::string_view second) {
  const auto [low, high] = std::minmax({Luminance(first), Luminance(second)});
  return (high + 0.05) / (low + 0.05);
}

void SanitizeColors(const json& colors, json& output, Issues* issues) {
  // These are the shell's default colors used underneath partial overrides.
  constexpr struct {
    std::string_view mode, chrome, panel, text;
  } palettes[] = {
      {"light", "#e8edf2", "#ffffff", "#202b3b"},
      {"dark", "#191d25", "#21262f", "#e7eaf0"},
  };
  DropUnknown(colors, "theme.colors", {"light", "dark"}, issues);
  for (const auto& palette : palettes) {
    const auto* mode = Field(colors, palette.mode);
    if (!mode) continue;
    const auto path = "theme.colors." + std::string(palette.mode);
    if (!mode->is_object()) {
      Issue(issues, path, "удалены некорректные переопределения цветов");
      continue;
    }
    auto cleaned = json::object();
    for (const auto& [key, value] : mode->items()) {
      if (key != "chrome" && key != "surface" && key != "panel" &&
          key != "text" && key != "muted" && key != "line") {
        Issue(issues, path, "удалено неизвестное поле цвета");
      } else if (!ValidColor(String(&value))) {
        Issue(issues, path + "." + key, "удалён некорректный цвет");
      } else {
        cleaned[key] = value;
      }
    }
    const auto effective = [&](std::string_view key, std::string_view fallback) {
      const auto value = String(Field(cleaned, key));
      return value.empty() ? fallback : value;
    };
    const auto text = effective("text", palette.text);
    if (Contrast(text, effective("chrome", palette.chrome)) < 3.0 ||
        Contrast(text, effective("panel", palette.panel)) < 3.0) {
      Issue(issues, path, "переопределения цветов сброшены из-за низкого контраста текста");
    } else {
      output[palette.mode] = std::move(cleaned);
    }
  }
}

void SanitizePreferences(const json& input, json& result, Issues* issues) {
  if (const auto* tabs = Section(input, "tabs", issues)) {
    DropUnknown(*tabs, "tabs", {"width", "showClose", "labels"}, issues);
    auto& out = result["tabs"];
    out["width"] = Number(*tabs, "width", out["width"].get<int>(), 120, 400, issues);
    for (const auto* key : {"showClose", "labels"})
      out[key] = Boolean(*tabs, key, out[key].get<bool>(), issues);
  }
  if (const auto* wm = Section(input, "wm", issues)) {
    DropUnknown(*wm, "wm", {"mode", "ratio", "gap", "headers"}, issues);
    auto& out = result["wm"];
    Choice(*wm, out, "mode", {"single", "split", "grid", "dwindle", "master"}, issues);
    out["ratio"] = Number(*wm, "ratio", out["ratio"].get<double>(), 0.2, 0.8, issues);
    out["gap"] = Number(*wm, "gap", out["gap"].get<int>(), 0, 24, issues);
    out["headers"] = Boolean(*wm, "headers", out["headers"].get<bool>(), issues);
  }
  if (const auto* theme = Section(input, "theme", issues)) {
    DropUnknown(*theme, "theme",
                {"mode", "accent", "colors", "font", "fontSize", "density", "radius",
                 "opacity", "animations", "icons"}, issues);
    auto& out = result["theme"];
    Choice(*theme, out, "mode", {"system", "light", "dark"}, issues);
    Choice(*theme, out, "density", {"compact", "normal", "comfortable"}, issues);
    Choice(*theme, out, "icons", {"line", "glyph"}, issues);
    const auto accent = String(Field(*theme, "accent"));
    if (ValidColor(accent)) out["accent"] = accent;
    else Issue(issues, "theme.accent", "восстановлен цвет акцента по умолчанию");
    const auto font = String(Field(*theme, "font"));
    if (ValidFont(font)) out["font"] = font;
    else Issue(issues, "theme.font", "восстановлен шрифт по умолчанию");
    if (const auto* colors = Section(*theme, "colors", issues))
      SanitizeColors(*colors, out["colors"], issues);
    out["fontSize"] = Number(*theme, "fontSize", out["fontSize"].get<int>(), 10, 18, issues);
    out["radius"] = Number(*theme, "radius", out["radius"].get<int>(), 0, 16, issues);
    out["opacity"] = Number(*theme, "opacity", out["opacity"].get<double>(), 0.6, 1.0, issues);
    out["animations"] = Boolean(*theme, "animations", out["animations"].get<bool>(), issues);
  }
}

json Bar(std::string_view id, json::initializer_list_t items, bool autohide = false) {
  return {{"id", id}, {"kind", "bar"}, {"autohide", autohide}, {"items", json::array(items)}};
}

json Panel(std::string_view id, std::string_view component, int size) {
  return {{"id", id}, {"kind", "panel"}, {"autohide", false},
          {"component", component}, {"size", size}};
}

void SanitizeItems(const json* items, json& output, bool vertical,
                   std::set<std::string_view>& used, std::vector<std::string_view>& moved,
                   Issues* issues) {
  if (!items || !items->is_array()) {
    Issue(issues, "items", "восстановлен пустой список компонентов");
    return;
  }
  for (const auto& item : *items) {
    const auto* component = FindComponent(String(&item));
    if (!component || component->panel) {
      Issue(issues, "items", "удалён недопустимый компонент панели инструментов");
    } else if (!component->multi && used.contains(component->id)) {
      Issue(issues, component->id, "удалён повторный компонент");
    } else if (vertical && component->horizontal_only) {
      used.insert(component->id);
      moved.push_back(component->id);
      Issue(issues, component->id, "компонент перенесён в первую верхнюю панель инструментов");
    } else if (output.size() == kMaxItems) {
      Issue(issues, "items", "компонент удалён из-за ограничения в 40 элементов");
    } else {
      if (!component->multi) used.insert(component->id);
      output.push_back(component->id);
    }
  }
}

void AssignIds(json& zones, Issues* issues) {
  std::set<std::string> used;
  for (auto zone : kZones) {
    for (auto& entry : zones[zone]) {
      const auto id = String(Field(entry, "id"));
      if (id.empty() || rb::WideToUtf8(rb::Utf8ToWide(id)) != id || !used.emplace(id).second) {
        entry.erase("id");
        Issue(issues, zone, "заменён отсутствующий, некорректный или повторный идентификатор");
      }
    }
  }
  int next = 1;
  for (auto zone : kZones) {
    for (auto& entry : zones[zone]) {
      if (entry.contains("id")) continue;
      std::string id;
      do {
        id = "bar-" + std::to_string(next++);
      } while (!used.insert(id).second);
      entry["id"] = std::move(id);
    }
  }
}

void RepairTop(json& top, const std::set<std::string_view>& used,
               std::vector<std::string_view>& additions, Issues* issues) {
  for (auto id : kMandatory) {
    if (used.contains(id)) continue;
    additions.push_back(id);
    Issue(issues, id, "восстановлен обязательный компонент");
  }
  if (additions.empty()) return;
  auto bar = std::find_if(top.begin(), top.end(), [](const json& entry) {
    return entry["kind"] == "bar";
  });
  if (bar == top.end()) {
    // The registry has five unique panel components, so there is room for a bar.
    top.push_back(Bar("", {}));
    bar = top.end() - 1;
    Issue(issues, "top", "создана верхняя панель инструментов");
  }
  auto& items = (*bar)["items"];
  while (items.size() + additions.size() > kMaxItems) {
    // A full bar always has removable items: only five IDs are mandatory or horizontal-only.
    auto item = items.end();
    const Component* component;
    do {
      component = FindComponent(String(&*--item));
    } while (component->mandatory || component->horizontal_only);
    Issue(issues, component->id, "освобождено место для восстановленного компонента");
    items.erase(item);
  }
  for (auto id : additions) items.push_back(id);
}

void SanitizeZones(const json& input, json& zones, Issues* issues) {
  DropUnknown(input, "zones", {"top", "bottom", "left", "right"}, issues);
  std::set<std::string_view> used;
  std::vector<std::string_view> moved;
  for (auto zone : kZones) {
    const auto* entries = Field(input, zone);
    if (!entries || !entries->is_array()) {
      Issue(issues, zone, "восстановлена зона по умолчанию");
      entries = &zones[zone];
    }
    auto output = json::array();
    const bool vertical = zone == "left" || zone == "right";
    for (const auto& entry : *entries) {
      if (output.size() == kMaxEntries) {
        Issue(issues, zone, "запись удалена из-за ограничения в 6 панелей");
        continue;
      }
      const auto kind = String(Field(entry, "kind"));
      if (kind != "bar" && kind != "panel") {
        Issue(issues, zone, "удалена запись неизвестного типа");
        continue;
      }
      auto cleaned = json{{"id", String(Field(entry, "id"))}, {"kind", kind}};
      if (kind == "panel") {
        const auto* component = FindComponent(String(Field(entry, "component")));
        if (!component || !component->panel) {
          Issue(issues, zone, "удалена панель с недопустимым компонентом");
          continue;
        }
        if (!used.insert(component->id).second) {
          Issue(issues, component->id, "удалён повторный компонент");
          continue;
        }
        DropUnknown(entry, zone, {"id", "kind", "autohide", "component", "size"}, issues);
        cleaned["component"] = component->id;
        cleaned["size"] = Number(entry, "size", 240, 160, 640, issues);
      } else {
        DropUnknown(entry, zone, {"id", "kind", "autohide", "items", "size"}, issues);
        auto& items = cleaned["items"] = json::array();
        SanitizeItems(Field(entry, "items"), items, vertical, used, moved, issues);
        if (vertical) cleaned["size"] = Number(entry, "size", 220, 40, 480, issues);
        else if (entry.contains("size")) Issue(issues, zone, "удалён размер горизонтальной панели");
      }
      cleaned["autohide"] = Boolean(entry, "autohide", false, issues);
      output.push_back(std::move(cleaned));
    }
    zones[zone] = std::move(output);
  }
  RepairTop(zones["top"], used, moved, issues);
  AssignIds(zones, issues);
}

void SanitizeHotkeys(const json& input, json& output, const std::vector<std::string>& commands,
                     Issues* issues) {
  for (const auto& [key, command] : input.items()) {
    Chord chord;
    if (!ParseChord(key, &chord)) {
      Issue(issues, "hotkeys", "удалено некорректное сочетание клавиш");
      continue;
    }
    const auto canonical = ChordToString(chord);
    if (canonical == "Ctrl+Alt+Shift+R") {
      Issue(issues, canonical, "сочетание зарезервировано для сброса интерфейса");
    } else if (!chord.ctrl && !chord.alt && (chord.vk < VK_F1 || chord.vk > VK_F12)) {
      Issue(issues, canonical, "сочетание требует Ctrl или Alt");
    } else if (!command.is_string() ||
               std::find(commands.begin(), commands.end(), String(&command)) == commands.end()) {
      Issue(issues, canonical, "удалена привязка к неизвестной команде");
    } else if (output.contains(canonical)) {
      Issue(issues, canonical, "удалена повторная привязка");
    } else if (output.size() == kMaxHotkeys) {
      Issue(issues, canonical, "привязка удалена из-за ограничения в 128 сочетаний");
    } else {
      if (canonical != key) Issue(issues, canonical, "исправлена запись сочетания клавиш");
      output[canonical] = command;
    }
  }
}

constexpr struct {
  std::string_view name;
  int vk;
} kKeys[] = {
    {"Backspace", VK_BACK}, {"Tab", VK_TAB}, {"Enter", VK_RETURN}, {"Escape", VK_ESCAPE},
    {"Space", VK_SPACE}, {"PageUp", VK_PRIOR}, {"PageDown", VK_NEXT}, {"End", VK_END},
    {"Home", VK_HOME}, {"Left", VK_LEFT}, {"Up", VK_UP}, {"Right", VK_RIGHT}, {"Down", VK_DOWN},
    {"Insert", VK_INSERT}, {"Delete", VK_DELETE},
    {";", VK_OEM_1}, {"=", VK_OEM_PLUS}, {",", VK_OEM_COMMA}, {"-", VK_OEM_MINUS},
    {".", VK_OEM_PERIOD}, {"/", VK_OEM_2}, {"`", VK_OEM_3}, {"[", VK_OEM_4},
    {"\\", VK_OEM_5}, {"]", VK_OEM_6}, {"'", VK_OEM_7},
};

int ParseKey(std::string_view key) {
  const auto lower = rb::ToLower(std::string(key));
  if (lower.size() == 1) {
    const auto c = lower.front();
    if (c >= 'a' && c <= 'z') return c - 'a' + 'A';
    if (c >= '0' && c <= '9') return c;
  }
  if ((lower.size() == 2 || lower.size() == 3) && lower[0] == 'f' &&
      lower[1] >= '1' && lower[1] <= '9') {
    int n = lower[1] - '0';
    if (lower.size() == 3) {
      if (lower[2] < '0' || lower[2] > '9') return 0;
      n = 10 * n + lower[2] - '0';
    }
    if (n <= 24) return VK_F1 + n - 1;
  }
  for (const auto& named : kKeys)
    if (rb::IEquals(named.name, key)) return named.vk;
  return 0;
}
}  // namespace

const std::vector<Component>& Components() {
  static const std::vector<Component> components = {
      {"tabs", "Вкладки", true, false, false, false},
      {"newtab", "Новая вкладка", false, false, false, false},
      {"back", "Назад", false, false, false, false},
      {"forward", "Вперёд", false, false, false, false},
      {"reload", "Обновить", false, false, false, false},
      {"home", "Главная", false, false, false, false},
      {"address", "Адресная строка", true, true, false, false},
      {"menu", "Меню", true, false, false, false},
      {"window-controls", "Управление окном", true, false, false, false},
      {"downloads", "Загрузки", false, false, false, false},
      {"bookmarks", "Закладки", false, false, false, false},
      {"history", "История", false, false, false, false},
      {"settings", "Настройки", false, false, false, false},
      {"find", "Поиск на странице", false, false, false, false},
      {"tabsearch", "Поиск вкладок", false, false, false, false},
      {"customize", "Настроить интерфейс", false, false, false, false},
      {"private-tab", "Приватная вкладка", false, false, false, false},
      {"net", "Сеть", false, false, false, false},
      {"mem", "Память", false, false, false, false},
      {"cache", "Веб-кэш", false, false, false, false},
      {"media", "Медиакэш", false, false, false, false},
      {"gallery", "Медиагалерея", false, false, false, false},
      {"workspaces", "Рабочие пространства", false, false, false, false},
      {"wm-mode", "Режим окон", false, false, false, false},
      {"status", "Статус", false, true, false, false},
      {"monitor", "Монитор ресурсов", false, false, true, false},
      {"network", "Сетевой центр", false, false, true, false},
      {"tablist", "Список вкладок", false, false, true, false},
      {"bookmarks-panel", "Панель закладок", false, false, true, false},
      {"history-panel", "Панель истории", false, false, true, false},
      {"downloads-panel", "Панель загрузок", false, false, true, false},
      {"separator", "Разделитель", false, false, false, true},
      {"spacer", "Отступ", false, false, false, true},
      {"flex", "Гибкий отступ", false, false, false, true},
  };
  return components;
}

const Component* FindComponent(std::string_view id) {
  const auto& components = Components();
  const auto it = std::find_if(components.begin(), components.end(),
                               [id](const Component& c) { return c.id == id; });
  return it == components.end() ? nullptr : &*it;
}

json DefaultConfig() {
  return {
      {"format", "rb-ui-layout"}, {"version", 1}, {"name", "Minimal"},
      {"zones",
       {{"top", json::array({Bar("main", {"tabs", "newtab", "flex", "window-controls"}),
                             Bar("nav", {"back", "forward", "reload", "address", "menu"})})},
        {"bottom", json::array()}, {"left", json::array()}, {"right", json::array()}}},
      {"tabs", {{"width", 190}, {"showClose", true}, {"labels", true}}},
      {"wm", {{"mode", "single"}, {"ratio", 0.5}, {"gap", 6}, {"headers", true}}},
      {"theme", {{"mode", "system"}, {"accent", "#245ab7"}, {"colors", json::object()},
                 {"font", "Segoe UI"}, {"fontSize", 12}, {"density", "normal"},
                 {"radius", 8}, {"opacity", 1.0}, {"animations", true}, {"icons", "line"}}},
      {"hotkeys", json::object()},
  };
}

const std::vector<json>& BuiltinTemplates() {
  static const auto templates = [] {
    const auto minimal = DefaultConfig();
    auto classic = minimal;
    classic["name"] = "Classic";
    classic["zones"]["top"][1] =
        Bar("nav", {"back", "forward", "reload", "home", "address", "downloads", "bookmarks", "menu"});
    classic["zones"]["bottom"].push_back(Bar("status", {"status", "flex", "net", "mem"}));

    auto vertical = minimal;
    vertical["name"] = "Vertical";
    vertical["zones"]["top"] = json::array(
        {Bar("nav", {"back", "forward", "reload", "address", "flex", "menu", "window-controls"})});
    vertical["zones"]["left"].push_back(Bar("main", {"tabs", "newtab"}));
    vertical["zones"]["left"][0]["size"] = 240;

    auto network = minimal;
    network["name"] = "Network Studio";
    network["theme"]["mode"] = "dark";
    network["zones"]["top"] = json::array({Bar(
        "nav", {"back", "forward", "reload", "address", "net", "mem", "cache", "menu", "window-controls"})});
    network["zones"]["left"].push_back(Bar("main", {"tabs", "newtab"}));
    network["zones"]["left"][0]["size"] = 220;
    network["zones"]["right"].push_back(Panel("monitor", "monitor", 240));
    network["zones"]["bottom"].push_back(Bar("status", {"status", "flex", "media", "workspaces"}));

    auto window_manager = minimal;
    window_manager["name"] = "Window Manager";
    window_manager["wm"]["mode"] = "dwindle";
    window_manager["zones"]["top"][0] =
        Bar("main", {"tabs", "newtab", "flex", "workspaces", "wm-mode", "window-controls"});

    auto immersive = minimal;
    immersive["name"] = "Immersive";
    immersive["zones"]["top"] = json::array({Bar(
        "main", {"back", "forward", "reload", "address", "tabs", "newtab", "flex", "menu",
                 "window-controls"}, true)});
    immersive["theme"]["radius"] = 0;
    return std::vector<json>{minimal, std::move(classic), std::move(vertical), std::move(network),
                             std::move(window_manager), std::move(immersive)};
  }();
  return templates;
}

json Sanitize(const json& input, const std::vector<std::string>& commands, Issues* issues) {
  try {
    auto result = DefaultConfig();
    if (!input.is_object()) {
      Issue(issues, "Конфигурация", "ожидался объект, восстановлен шаблон Minimal");
      return result;
    }
    DropUnknown(input, "Конфигурация",
                {"format", "version", "name", "zones", "tabs", "wm", "theme", "hotkeys"}, issues);
    const auto* format = Field(input, "format");
    const auto* version = Field(input, "version");
    if (!format || *format != result["format"])
      Issue(issues, "format", "восстановлен формат rb-ui-layout");
    if (!version || !version->is_number_integer() || *version != 1)
      Issue(issues, "version", "восстановлена версия 1");
    const auto name = String(Field(input, "name"));
    auto clean_name = CleanName(name);
    if (clean_name.empty()) Issue(issues, "name", "восстановлено имя шаблона Minimal");
    else {
      if (clean_name != name) Issue(issues, "name", "скорректировано имя шаблона");
      result["name"] = std::move(clean_name);
    }
    if (const auto* zones = Section(input, "zones", issues))
      SanitizeZones(*zones, result["zones"], issues);
    SanitizePreferences(input, result, issues);
    if (const auto* hotkeys = Section(input, "hotkeys", issues))
      SanitizeHotkeys(*hotkeys, result["hotkeys"], commands, issues);
    return result;
  } catch (...) {
    Issue(issues, "Конфигурация", "ошибка проверки, восстановлен шаблон Minimal");
    return DefaultConfig();
  }
}

json SanitizeText(std::string_view text, const std::vector<std::string>& commands, Issues* issues) {
  if (text.size() > kMaxText) {
    Issue(issues, "Конфигурация", "файл превышает 256 КБ, восстановлен шаблон Minimal");
    return DefaultConfig();
  }
  // The JSON lexer treats a raw NUL as end of input.
  if (text.find('\0') != text.npos) {
    Issue(issues, "Конфигурация", "недопустимый нулевой байт, восстановлен шаблон Minimal");
    return DefaultConfig();
  }
  // Non-throwing parse and catch (...): inside the browser DLL a json exception thrown here was not
  // matched by catch (...) (CEF builds its targets with _HAS_EXCEPTIONS=0).
  try {
    json parsed = json::parse(text, nullptr, false);
    if (!parsed.is_discarded()) return Sanitize(parsed, commands, issues);
  } catch (...) {
  }
  Issue(issues, "Конфигурация", "ошибка чтения JSON, восстановлен шаблон Minimal");
  return DefaultConfig();
}

bool ParseChord(std::string_view text, Chord* out) {
  if (std::count(text.begin(), text.end(), '+') > 3) return false;
  const auto tokens = rb::Split(text, '+', true);
  Chord chord;
  for (size_t i = 0; i + 1 < tokens.size(); ++i) {
    const auto token = rb::ToLower(rb::Trim(tokens[i]));
    if (token == "ctrl" && !chord.ctrl) chord.ctrl = true;
    else if (token == "alt" && !chord.alt) chord.alt = true;
    else if (token == "shift" && !chord.shift) chord.shift = true;
    else return false;
  }
  chord.vk = ParseKey(rb::Trim(tokens.back()));
  if (!chord.vk) return false;
  if (out) *out = chord;
  return true;
}

std::string ChordToString(const Chord& chord) {
  std::string key;
  if ((chord.vk >= 'A' && chord.vk <= 'Z') || (chord.vk >= '0' && chord.vk <= '9')) {
    key = static_cast<char>(chord.vk);
  } else if (chord.vk >= VK_F1 && chord.vk <= VK_F24) {
    key = "F" + std::to_string(chord.vk - VK_F1 + 1);
  } else {
    for (const auto& named : kKeys)
      if (named.vk == chord.vk) key = named.name;
  }
  if (key.empty()) return {};
  return std::string(chord.ctrl ? "Ctrl+" : "") + (chord.alt ? "Alt+" : "") +
         (chord.shift ? "Shift+" : "") + key;
}
}
