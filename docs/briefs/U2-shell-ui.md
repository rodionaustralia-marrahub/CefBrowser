# U2 — the customisable HTML shell

You are rewriting the browser chrome of a CEF browser. Read first, completely: `UI_ARCHITECTURE.md` (the
contract), then the current shell you replace: `src/ui/shell.html`, `src/ui/shell.css`, `src/ui/shell.js`,
and the shared helpers `src/ui/rb.js`, `src/ui/ui.css`. Skim `src/ui/pages.js` for house style.

House style: vanilla ES2020, no frameworks, no build step, no external resources, `'use strict'` IIFE
modules attached to one global `rbShell`, same formatting as shell.js. All user-visible text in Russian.

## What exists around you

- The shell document now fills the WHOLE window. Real web pages are native views placed above it inside
  the rectangle you report with `rb.call('ui.viewport', {x, y, w, h, hidden})`. Anything you draw inside
  that rectangle is covered by a page unless `hidden` is true. So HTML never overlaps a page: chrome lives
  in the four edge zones; pane headers/splitters live in the gaps the tiler leaves; full-window UI
  (Customize, dialogs, tab search) first hides the pages (`hidden: true`) and shows a neutral backdrop.
- Native IPC and events are listed in UI_ARCHITECTURE.md section 5 and are being implemented by another
  agent right now, exactly as written there. Existing calls you keep using are visible in shell.js
  (`tabs.*`, `cmd.run`, `win.control`, `win.menu`, `nav.suggest`, `bookmarks.*`, `perm.answer`, events
  `tabs`, `net`, `mem`, `find`, `command`, `permission`, `toast`, `status`). Extra data sources:
  `cache.stats` (call; look at pages.js for its fields), `media.status` (call), `net.state` (call).
  Do not invent other native calls; if you need one, list it in your report instead.
- `ui.config.get` returns `{config, issues, components:[{id,title,mandatory,horizontalOnly,panel,multi}],
  commands:[{name,title}], templates:[config...] (built-in), userTemplates:[config...]}`.
  The native validator is the authority: after `ui.config.set` always adopt the returned `config`.

## Files to write (only under `src/ui/`; do not touch C++, CMake, tests or docs)

`shell.html`, `shell.css`, and modules in `src/ui/shell/`: `registry.js`, `layout.js`, `theme.js`,
`tabs.js`, `wm.js`, `templates.js`, `customize.js`, `hotkeys.js` (editor part), `main.js`.
Delete the old `shell.js` and remove the old `?role=side` mode. Scripts are served from `rb://app/<path>`;
subfolders work (check `src/app/scheme.cc` and the copy step in `src/app/CMakeLists.txt`; if subfolders
would NOT be served or copied, keep the files flat as `src/ui/shell-*.js` and say so).
Also make `theme.js` usable by the internal pages: `pages.js` should load the stored theme through
`ui.config.get` and react to the `ui.config` event so internal pages follow light/dark/accent (smallest
possible change to pages.js and ui.css; map onto the CSS variables ui.css already uses).

## Requirements

1. **Registry** (`rbShell.registry.define({id, render(ctx) -> HTMLElement, mount?, unmount?, orient?})`):
   one renderer per component id of section 4 of the architecture file. `ctx` gives `{bar, zone,
   vertical, config}`. A component subscribes to events in `mount` and MUST unsubscribe in `unmount`;
   nothing of a component that is not in the layout may run. Function is separate from look: the same
   component must render sensibly in a horizontal bar, in a narrow vertical bar (icon only + tooltip) and,
   for panel components, in a panel. All figures are live data from the calls/events above. If a data
   source is unavailable show "нет данных", never a made-up number. `net` must show the status/message
   the native state reports verbatim in its tooltip (unverified features are labelled by the native side).
2. **LayoutEngine**: builds the four zones from `config.zones` around a `#viewport` element; top/bottom
   bars horizontal, left/right bars vertical with their `size`; entries are ordered outermost first.
   Reports the viewport rectangle on every change (ResizeObserver + after each render), rounded ints.
   Draggable window regions: bar background is `-webkit-app-region: drag`, every control `no-drag`
   (keep it working exactly like the current strip). Autohide: a bar/panel with `autohide` collapses to a
   4 px edge and expands on hover or keyboard focus inside it; expanding changes the viewport (pages are
   resized, never overlapped). When the bar holding `address` is collapsed, show the non-configurable
   **origin pill** (host + security state from the active tab: https / не защищено / приватная / браузер)
   at the top edge, and never hide permission prompts or the find bar — they render in a fixed
   "attention strip" directly under the top zone, outside user control.
3. **TabPresentationManager** (`tabs` component): horizontal strip in horizontal bars (everything the
   current strip does: favicon, title, state badges, loading bar, close, middle-click, context menu via
   `tabs.menu`, reorder by drag, `config.tabs.width/showClose/labels`), vertical list in vertical bars
   (title + second line with state/memory/host, filter box when the bar is ≥160 px wide, icon-only when
   narrower). Shows only tabs of the current workspace (`tab.ws === wm.current`).
4. **ThemeEngine**: `mode` system/light/dark (follow `prefers-color-scheme` live), accent, per-mode colour
   overrides, font, fontSize, density (control size/padding), radius, opacity (shell background alpha is
   not available — apply opacity to bar backgrounds over the window colour), animations on/off, icon set
   `line` (current inline SVG set, extend it) or `glyph` (Unicode). Default tokens:
   light chrome `#e8edf2`, surface `#f7f9fc`, panel `#ffffff`, text `#202b3b`, muted `#667789`, line `#dce3eb`;
   dark chrome `#191d25`, surface `#13171e`, panel `#21262f`, text `#e7eaf0`, muted `#a3adbb`, line `#353e4b`;
   accents light/dark: blue `#245ab7`/`#90b8ff` (default), teal `#006d77`/`#79dfc0`, violet `#7555b5`/`#c1a6ff`,
   rose `#a74470`/`#f4a7c5`, amber `#94600c`/`#f4ca72`. Focus ring `#6fa9ff`. Transitions 0.15 s only.
   Theme, layout and tab presentation are separate sections and can be changed independently.
5. **Customize UI** (`rbShell.customize.enter()/exit()`; opened by command event `customize-ui`, the
   `customize` component and the main menu): pages are hidden; the real bars stay where they are and
   become editable; the centre shows the editor with tabs "Компоновка", "Тема", "Шаблоны", "Клавиши".
   With the mouse the user can: drag any item to any position of any bar (insertion marker shown); drag
   items from a palette of all components not in the layout (plus separator/spacer/flex, unlimited);
   drop an item on the palette or a trash area to remove it (mandatory ones refuse with a hint); drag a
   whole bar/panel by its grip to another position or another zone (all four zones highlight as drop
   targets, also when empty); add a bar or a panel to any zone; resize vertical bars and panels by
   dragging their inner edge; per-entry popover: autohide, size, remove. Moving `tabs` to a bar on
   another edge is how tabs move to any of the four edges; also offer four quick buttons "Вкладки:
   сверху/снизу/слева/справа" that do the equivalent move. Every edit previews immediately in the real
   window. Undo/Redo (Ctrl+Z / Ctrl+Y, buttons, at least 100 steps), "Отменить изменения" (restore the
   config from before entering), "Применить" (`ui.config.set`), "Стандартный интерфейс" (`ui.config.reset`).
   Nothing needs a restart. Implement dragging with pointer events (pointerdown/move/up + elementFromPoint),
   NOT HTML5 drag-and-drop, so automated tests can drive it with synthetic mouse events.
   Theme tab: all ThemeEngine fields with live preview. Templates tab: built-in + user templates as cards
   with a small schematic preview; apply whole or only "компоновка" / "тема" / "вкладки"; "Сохранить как
   шаблон" (`ui.templates.put`), delete user template, "Экспорт JSON" (`ui.config.export`), "Импорт JSON"
   (`ui.config.import`, show returned issues, then preview). Hotkeys tab: table command → chord, click to
   record a chord, conflicts flagged, reset row; writes `config.hotkeys`.
6. **Window Manager UI** (`wm.js`): from the `wm` event draw, for modes other than `single`, a pane
   header at the top of every tile rectangle (grip, favicon, title, close = `wm.remove`), an accent focus
   ring on the focused tile, a dashed outline on a drop target, and a splitter in the main gap that sets
   `ratio` by dragging (`wm.set`). Dragging a pane header onto another pane = `wm.swap`; dragging a tab
   from the tab presentation onto a pane = `wm.place`; clicking a header = `wm.focus`. Components
   `wm-mode` (Single/Split/Grid/Dwindle/Master) and `workspaces` (switch, add, rename, remove, max 8,
   shows "N видимых · M скрытых"). Empty tiles show a hint to drop a tab.
7. Keep everything the current shell does: address field behaviour and suggestions, security chip,
   bookmark star, tab state text, find bar, permission prompts (one at a time), toasts, window controls,
   double-click on bar background to maximise, `window.rbFocusAddress()`.
8. **Test hooks** (used by automated tests through DevTools): `data-zone="top|bottom|left|right"` on zone
   elements, `data-entry="<id>"` on bars/panels, `data-item="<component id>"` on rendered items,
   `data-palette="<component id>"` on palette items, and
   `rbShell.test = { config(), viewport(), customizing(), undo(), redo(), enter(), exit(apply:boolean) }`.
9. Robustness: if `ui.config.get` fails or rendering throws, render the built-in Minimal bar set
   hard-coded in `main.js` and log the error — the user must never be left without address bar, menu
   and window controls.

## Checks you can run

No browser build here (do not run cmake or the browser). Run `node --check` on every JS file. Report: file
list with line counts, deviations from this brief, native calls you wished you had.
