# U1 — core: UI configuration validator, component table, built-in templates

Read first: `docs/briefs/COMMON.md` (conventions), `UI_ARCHITECTURE.md` (sections 3 and 4 are the spec),
one existing core module with its test for style (e.g. `src/core/net/zapret.{h,cc}`,
`tests/unit/net_zapret_test.cc`) and `tests/unit/main.cc` for the test macros.

Write ONLY these files (the build globs `src/core/**` and `tests/unit/*.cc`, no CMake edits needed):
`src/core/ui/config.h`, `src/core/ui/config.cc`, `tests/unit/ui_config.cc`.
Do not touch anything else. Another agent is editing `src/ui/**` and `src/app/**` at the same time.
No CEF headers; C++20; nlohmann json via `#include "json.hpp"` like the other core files.

## API (exact — other code is being written against it)

```cpp
namespace rb::ui {
using json = nlohmann::json;

struct Component {
  const char* id;
  const char* title;       // Russian, short, shown in the palette
  bool mandatory;          // must exist exactly once
  bool horizontal_only;    // only in bars of the top/bottom zones
  bool panel;              // used as {"kind":"panel","component":id}, not as a bar item
  bool multi;              // separator / spacer / flex: any number of instances
};
const std::vector<Component>& Components();          // the table of UI_ARCHITECTURE.md section 4
const Component* FindComponent(std::string_view id);

json DefaultConfig();                                // the "Minimal" template
const std::vector<json>& BuiltinTemplates();         // Minimal, Classic, Vertical, Network Studio, Window Manager, Immersive

// Returns a config that is always safe to apply. Never throws. |commands| are the command names
// hotkeys may refer to. Every correction appends one human-readable Russian line to |issues|.
json Sanitize(const json& input, const std::vector<std::string>& commands, std::vector<std::string>* issues);
// Convenience for files/imports: size limit 256 KB, parse errors -> DefaultConfig() plus an issue.
json SanitizeText(std::string_view text, const std::vector<std::string>& commands, std::vector<std::string>* issues);

struct Chord { bool ctrl = false, alt = false, shift = false; int vk = 0; };   // Windows virtual-key code
bool ParseChord(std::string_view text, Chord* out);   // "Ctrl+Shift+T", "F11", "Alt+Left", "Ctrl+Tab", "Ctrl+1", "Ctrl+=" ...
std::string ChordToString(const Chord& c);            // canonical form: Ctrl+Alt+Shift+Key
}
```

## Rules for Sanitize (all from UI_ARCHITECTURE.md section 3, plus)

- Output always has every section (`format`, `version`, `name`, `zones` with the four arrays, `tabs`, `wm`,
  `theme`, `hotkeys`) with valid values; missing values come from DefaultConfig().
- `name`: string, 1–48 chars after trimming, control characters removed.
- Zone entries: `id` unique (regenerate `bar-N` when missing/duplicate), `kind` bar|panel, `autohide` bool,
  `size` clamped (bars in left/right 40–480 default 220; panels 160–640 default 240; ignored for
  horizontal bars), max 6 entries per zone, max 40 items per bar. A panel's `component` must be a panel
  component, otherwise the entry is dropped. Empty bars are kept (the user may be filling them).
- Items: known non-panel ids only; non-multi ids must be unique across the whole config (later duplicates
  dropped); `horizontal_only` items found in a left/right bar are moved to the first top bar.
- Mandatory components missing → appended to the first bar of `top` (created if there is none) in the
  order address, tabs, menu, window-controls, each with an issue line.
- `tabs`: width 120–400, bools. `wm`: mode in single|split|grid|dwindle|master, ratio 0.2–0.8, gap 0–24, headers bool.
- `theme`: mode system|light|dark; accent and every value in `colors` must match `#rrggbb` (keys allowed:
  chrome, surface, panel, text, muted, line — per-mode objects `colors.light` / `colors.dark`); if the WCAG
  contrast of text vs chrome, or text vs panel, is below 3.0 for a mode, drop that mode's overrides; font:
  1–40 chars of letters, digits, space, `-`, `_`; fontSize 10–18; density compact|normal|comfortable;
  radius 0–16; opacity 0.6–1; animations bool; icons line|glyph.
- `hotkeys`: object chord → command. Keep only entries whose chord parses, whose command is in |commands|,
  that are not `Ctrl+Alt+Shift+R`, and that have Ctrl or Alt unless the key is F1–F12; keys are rewritten in
  canonical form; max 128 entries.
- Sanitize(Sanitize(x)) == Sanitize(x), and Sanitize of each built-in template returns it unchanged with no
  issues (when given a command list that contains the commands its hotkeys use — built-ins should simply
  carry an empty `hotkeys` object; defaults live in the app).

## Built-in templates (all are plain configs for the same engine)

- **Minimal** (default): top bar 1 `tabs newtab flex window-controls`, top bar 2 `back forward reload address menu`. Nothing else.
- **Classic**: top: `tabs newtab flex window-controls`; `back forward reload home address downloads bookmarks menu`; bottom bar `status flex net mem`.
- **Vertical**: top: `back forward reload address flex menu window-controls`; left bar size 240: `tabs newtab`.
- **Network Studio**: dark theme; top: `back forward reload address net mem cache menu window-controls`; left bar 220 `tabs newtab`; right panel `monitor` 240; bottom bar `status flex media workspaces`.
- **Window Manager**: top: `tabs newtab flex workspaces wm-mode window-controls`; `back forward reload address menu`; wm mode `dwindle`.
- **Immersive**: one top bar, autohide true: `back forward reload address tabs newtab flex menu window-controls`; theme opacity 1, radius 0.

## Tests (tests/unit/ui_config.cc)

Cover: default is valid and idempotent; every built-in is unchanged by Sanitize; garbage inputs (non-object,
arrays, wrong types, 1 MB text) give a usable config; removing each mandatory component puts it back; address
in a left bar is moved; duplicate ids; unknown component/zone/kind dropped; clamps; low-contrast theme
rejected; reserved and modifier-less hotkeys rejected; chord parse/format round trip for a dozen chords.

## Done means

`tools\build.ps1 -NoApp` succeeds and `build\core\rb_tests.exe` passes with your new tests. Report: files
written, number of tests, anything in the spec you could not satisfy.
