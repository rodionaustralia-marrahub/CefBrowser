# UI architecture — "Freedom of Taste"

One browser, one component system, many layouts. This file is the contract between the native
layer (C++) and the shell (HTML/JS). Status of each part is tracked in `UI_TEST_REPORT.md`.

## 1. Shape

```
CefWindow (frameless, FillLayout)
└─ root panel (no layout manager, Window::Relayout places children)
   ├─ shell BrowserView  rb://app/shell.html      fills the whole window, ONE renderer for all chrome
   └─ page BrowserViews  one per loaded tab       siblings above the shell, placed in the rectangles
                                                  the tiling engine computes inside the "viewport"
```

- The shell draws every bar, panel, tab presentation, pane header, splitter and the editor. It tells
  the native side where the page area is (`ui.viewport`). Web pages are real `CefBrowserView`s; no
  iframes, no webviews inside the shell.
- Hidden bars/panels are not rendered and cost no process: there is exactly one shell renderer in
  every layout (before this phase the vertical layout needed two).
- Native popups (menus) are used wherever chrome must overlap a page; HTML chrome never overlaps a
  page view. When the shell needs the whole window (Customize UI, dialogs) it hides the page views
  with `ui.viewport {hidden:true}`; pages stay alive.

Trust boundary is unchanged: `cefQuery` exists only in main frames of `rb://app/`, page views use the
sandboxed tab client, the address text and security state come from the native tab model.

## 2. Modules

| Requested module | Where | What it is |
|---|---|---|
| ConfigurationValidator | `src/core/ui/config.{h,cc}` (C++, unit-tested) | sanitises every layout before it is stored or applied |
| UIComponentRegistry | `core/ui/config.cc` table (ids, flags) + `src/ui/shell/registry.js` (renderers) | function is separate from presentation: one id, one renderer, any bar |
| LayoutEngine | `src/ui/shell/layout.js` | layout JSON → DOM zones; reports the viewport |
| ThemeEngine | `src/ui/shell/theme.js` | theme JSON → CSS custom properties |
| TemplateManager / ProfileManager | `src/ui/shell/templates.js` + native `ui.templates.*` | six built-in presets, user templates, import/export |
| DragDropManager, DockManager, ToolbarManager, SidebarManager | `src/ui/shell/customize.js` | Customize UI: drag items/bars between zones, resize, autohide, undo/redo |
| TabPresentationManager | `src/ui/shell/tabs.js` | the `tabs` component: strip in horizontal bars, list in vertical bars |
| WindowManager, WorkspaceManager | `src/core/ui/tiling.{h,cc}` + `src/app/wm.cc` + `src/ui/shell/wm.js` | tiling of real page views, workspaces |
| HotkeyManager | `src/app/hotkeys.cc` + editor in `customize.js` | accelerator table from the layout JSON |

## 3. Layout JSON (`rb-ui-layout`, version 1)

```json
{
  "format": "rb-ui-layout", "version": 1, "name": "Minimal",
  "zones": {
    "top":    [ { "id": "main", "kind": "bar", "autohide": false,
                  "items": ["tabs", "newtab", "flex", "window-controls"] },
                { "id": "nav", "kind": "bar", "autohide": false,
                  "items": ["back", "forward", "reload", "address", "menu"] } ],
    "bottom": [], "left": [], "right": []
  },
  "tabs":  { "width": 190, "showClose": true, "labels": true },
  "wm":    { "mode": "single", "ratio": 0.5, "gap": 6, "headers": true },
  "theme": { "mode": "system", "accent": "#245ab7", "colors": {}, "font": "Segoe UI", "fontSize": 12,
             "density": "normal", "radius": 8, "opacity": 1, "animations": true, "icons": "line" },
  "hotkeys": { "Ctrl+T": "new-tab" }
}
```

- A zone is an ordered list of entries, outermost first. `kind: "bar"` holds items; in `top`/`bottom`
  it is horizontal, in `left`/`right` vertical (`size` = width in px, 40–480). `kind: "panel"` hosts one
  panel component (`"component": "monitor"`, `size` 160–640).
- Items are component ids, or `separator`, `spacer` (fixed gap), `flex` (free space).
- Tabs are a component: moving `tabs` into a bar of another zone moves the tabs to that edge.
- Theme (colours), layout (zones) and tab presentation (`tabs`) are independent sections; a template
  may be applied whole or per section.

### Validator rules (cannot be customised away)

1. Unknown fields, zones, kinds, component ids, commands are dropped; numbers are clamped; the file is
   limited to 256 KB; at most 6 entries per zone and 40 items per bar.
2. `address`, `tabs`, `menu`, `window-controls` are mandatory and unique. If one is missing it is put
   back into the first top bar. `address` (it carries the security chip) lives only in a horizontal bar.
3. Theme: colours must be `#rrggbb`; text/chrome contrast below 3:1 → the colour pair is replaced by the
   built-in one; `opacity` 0.6–1; font name from a character allowlist; sizes clamped.
4. Hotkeys: `Ctrl+Alt+Shift+R` (emergency UI reset) is reserved; a chord without a modifier is accepted
   only for F-keys.
5. An autohidden bar that contains `address` is allowed, but the shell then keeps the *origin pill*
   (host + security state, from the native tab model) and permission prompts visible at all times. The
   pill and the prompts are not components and cannot be moved, restyled transparent or removed.

Emergency reset: `Ctrl+Alt+Shift+R`, the command `ui-reset`, or starting with `--rb-reset-ui`.
A layout that fails validation as a whole is replaced by Minimal and the reason is logged.

## 4. Components

Flags: M mandatory, H horizontal bars only, P panel (zone entry of its own).

| id | flags | function |
|---|---|---|
| `tabs` | M | tab presentation of the current workspace |
| `newtab` | | new tab |
| `back` `forward` `reload` `home` | | navigation |
| `address` | M H | address field, security chip, bookmark star, tab state |
| `menu` | M | main menu (native popup) |
| `window-controls` | M | minimise / maximise / close |
| `downloads` `bookmarks` `history` `settings` `find` `tabsearch` `customize` `private-tab` | | commands |
| `net` | | ProxyHead: live mode and status → about:proxyhead |
| `mem` | | Adaptive Memory Manager: live private bytes, loaded/total tabs → about:resources |
| `cache` | | Adaptive Web Cache: live size and hit rate → about:mediagallery |
| `media` | | Intelligent Media Cache: active buffer mode and jobs |
| `gallery` | | MediaGallery |
| `workspaces` | | workspace switcher |
| `wm-mode` | | tiling mode switcher |
| `status` | H | hover/status text |
| `monitor` | P | live tiles: memory, network, media cache, web cache |
| `tablist` | P | searchable vertical tab list with per-tab memory |
| `bookmarks-panel` `history-panel` `downloads-panel` | P | lists backed by the existing IPC |
| `separator` `spacer` `flex` | | layout helpers, any number |

Every value shown by `net`, `mem`, `cache`, `media`, `monitor` comes from the existing IPC/events
(`net.state`, `mem`, `cache.stats`, `media.status`). No demo numbers. Network features that were not
verified live carry the status text the native side reports (for DPI: "не проверено на реальной
блокировке").

## 5. Native interface (shell ⇄ C++)

Calls (`rb.call`):

| call | args → result |
|---|---|
| `ui.config.get` | → `{config, issues[], components[], commands[], builtin}` |
| `ui.config.set` | `{config}` → `{config, issues[]}`; validated, stored in `<profile>/ui/layout.json`, hotkeys applied, event `ui.config` |
| `ui.config.reset` | → `{config}` (Minimal) |
| `ui.config.export` | `{config}` → save dialog, `{path}` |
| `ui.config.import` | → open dialog, `{config, issues[]}` (validated, not applied) |
| `ui.templates.get` / `put {config}` / `remove {name}` | user templates in `<profile>/ui/templates.json` |
| `ui.viewport` | `{x, y, w, h, hidden}` — page area in CSS px; native keeps the insets and re-tiles on every window resize |
| `wm.state` | → state (below) |
| `wm.set` | `{mode?, ratio?, gap?, headers?}` |
| `wm.place` `{tab, slot}` · `wm.swap` `{a, b}` · `wm.focus` `{slot}` · `wm.remove` `{slot}` | panes |
| `ws.add {name}` · `ws.remove {id}` · `ws.rename {id, name}` · `ws.switch {id}` · `ws.moveTab {tab, ws}` | workspaces (max 8) |

Events: `ui.config {config}`, `wm {mode, ratio, gap, headers, focus, tiles:[{slot, tab, x, y, w, h}],
workspaces:[{id, name, tabs}], current}`, and the existing `tabs` (each tab now has `ws`, `visible`),
`net`, `mem`, `status`, `permission`, `find`, `command`, `toast`.

Tile rectangles in `wm` are in window CSS px and include the pane header (26 px when `headers` and the
mode is not `single`); the shell draws headers, focus ring and splitters at those rectangles.

## 6. Window Manager

- **Browser Entity** = `Tab`. A tab in the strip and a pane in a tiling are the same object with the
  same `CefBrowserView`; changing mode only changes bounds/visibility, the page keeps running.
- A workspace owns its tabs, a mode, a ratio and an ordered list of panes (tab ids).
  `single` shows one pane (the active tab); `split` 2; `grid`, `dwindle`, `master` up to 8.
- Geometry is one pure function `rb::ui::Tile(mode, n, area, ratio, gap)` (unit-tested).
  New modes (Tree, Canvas, Kanban, Timeline) are added as another `Mode` + a branch there; panes,
  focus, workspaces and persistence do not change.
- Visible panes count as active for the Memory Manager (never frozen or discarded).
- Workspaces and panes are saved with the session (`ui.wm` in the profile database).

## 7. Performance and safety notes

- One shell renderer in all layouts; panels not present in the layout create no DOM, timers or IPC
  subscriptions (components subscribe on mount, unsubscribe on unmount).
- Page views of other workspaces stay hidden and are frozen/discarded by the Memory Manager as usual.
- The shell never receives page content; pages never receive shell APIs.
