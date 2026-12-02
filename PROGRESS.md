# Progress

Status words: DONE = built and verified by a test that was actually run; PARTIAL = works with a stated
gap; BLOCKED = could not be run, reason given; NOT DONE = not implemented.

## Stage 0 — toolchain and CEF baseline — DONE
- Visual Studio Build Tools 2022 17.14 (MSVC), Windows SDK 10.0.26100, CMake 4.4, Ninja.
- CEF 158.0.6+g23f1736 (Chromium 158.0.8127.89), standard windows64 distribution, SHA-1 verified.
- `cefsimple` built from `C:\Dev\CefBrowser` and started; renderers sandboxed.
- Note: `C:\Dev\GeckoBrowser\upstream` (209 957 files) still exists on disk. Nothing from it is used.

## Stage 1 — project skeleton — DONE
`rb_core` static library + `rb_tests`, pinned dependencies (`tools/fetch-deps.ps1`, `DEPENDENCIES.md`),
reproducible build entry (`tools/build.ps1`).

## Stage 2 — core modules (no CEF) — DONE, 72 unit tests pass
Written by three Codex CLI runs from the briefs in `docs/briefs/`, reviewed and re-tested here:
cache store / HTTP policy / HLS / buffer policy; memory metrics and policy; profile DB and settings;
proxy profiles, Xray config, zapret strategies, DNS, probes, scoring, mode planner, DPAPI; signed updates.

## Stage 3 — browser shell — DONE (limits listed in MVP_REPORT.md)
Frameless CEF Views window, own HTML shell, horizontal/vertical tabs, address bar with suggestions,
navigation, history, bookmarks (import/export), downloads, profiles, private tabs, session restore,
context menus, themes, settings, find in page, permission prompts, popup handling, error pages.

## Stage 4 — Adaptive Memory Manager — DONE
Six states, real freeze and discard, protection rules, pressure levels with hysteresis, Resource Control Center.

## Stage 5 — Unified Cache & Media Engine — DONE for images, files, progressive media and HLS VOD; PARTIAL for MSE sites
Tee / serve / revalidate, L1 + L2, dedup, TTL/LRU, five buffering modes, prefetcher.
DASH manifests are not parsed; YouTube depth is limited to what its player decides (see MVP_REPORT.md).

## Stage 6 — about:mediagallery — DONE
Previews, search, filters, sorting, grouping, metadata, local playback, pin, clear, MOVE with integrity check.

## Stage 7 — ProxyHead — DONE for Proxy and DNS; DPI mode built, live run BLOCKED
Xray profiles/subscriptions/scoring/fail-closed/recovery, DoH providers and ranking, diagnostics,
zapret preset library/editor/validator/import/export/history/evaluation logic, privileged helper.
Starting winws2 with the WinDivert driver needs the owner's explicit consent and was not run.

## Stage 8 — security, updates, portable build — DONE with a test signing key
De-elevation, sandbox enforced, DPAPI, hash pins, signed update check/download/apply, `tools/package.ps1`.
Production signing key and publishing are the owner's decision and were not done.

## Stage 9 — tests and reports — see TEST_REPORT.md

## Bugs found by running the real browser (all fixed)
| Symptom | Cause | Fix |
|---|---|---|
| GPU/renderer launch failed, error 49 | restricted token still owned by Administrators (deny-only) | set token owner and default DACL to the user |
| crash 30 ms after start | CEF 158 dereferences a null `CefCompletionCallback` in `CloseAllConnections` | always pass a callback |
| blank content area | shell view returned a preferred size with width 0, CEF ignored it | non-empty preferred size |
| closing a tab closed the window | `CloseBrowser` on a BrowserView asks the top-level window to close | destroy the tab's view instead |
| nothing was ever stored in the cache | `CefThread::IsRunning()` is false off the creating thread, tasks were dropped | post through the stored task runner |
| HTML pages stored as "documents" | MIME classification | pages/scripts/styles excluded from the unified cache |
| long video never "complete" | player keeps one connection open; bytes were committed only at the end | rolling 2 MB segment commits |
| range requests from cache failed | CEF calls `Skip()` and expects the handler to answer 206 itself | handler implements `Skip`, sets 206 + Content-Range |
| tabs unloaded 30 ms after switching away | low-RAM policy without hysteresis | 60 s (15 s critical) background time before a pressure discard |
| form-result page failed after restore | POST page reloaded with GET | POST result pages are protected from discard |

## 2026-12-01 — UI Phase (0.2.0)

Единая HTML-оболочка, движок компоновки, редактор Customize UI, темы, шесть шаблонов, Window Manager и рабочие
пространства, горячие клавиши из конфигурации. UI-набор 14/14, модульные 88/88, прежние наборы без новых отказов.
Z6 запускался вживую один раз: частично, FAIL; повторный запуск требует отдельного согласия.

## 2026-12-01 — выпуск 0.2.0

Публичный репозиторий, сборка выпусков в GitHub Actions, ключ выпусков для подписи обновлений, tester.exe для
полевой проверки Z6/Z7, исправления темы и четырёх замечаний эвристического разбора. UI-набор 16/16.

## 2026-12-02 — 0.3.0

Панель «Сетевой центр» в оболочке (прокси, обход DPI, защищённый DNS; команда `network-center`). Тесты
обновлений отвязаны от собственной версии приложения. Модульные 88/88, UI-набор 17/17, `update` 6/6.
Включение прокси и обхода DPI из панели вживую не проверено.
