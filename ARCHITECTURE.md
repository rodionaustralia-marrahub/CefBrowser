# CefBrowser — Resilient Browser MVP v0.1: architecture

Windows x64 browser on CEF 158 (Chromium 158, Blink, V8), C++20, MSVC, CMake + Ninja, SQLite, JSON.
Built on the official CEF binary distribution; Chromium itself is not patched (see "Source changes").

## Shape: modular monolith, multi-process, isolated privileged helper

```
CefBrowser.exe  (CEF's signed bootstrap.exe, renamed; owns the sandbox)
└─ CefBrowser.dll  (src/app, all of the browser's own logic; RunWinMain)
   ├─ browser process ── medium integrity, never elevated (drops an admin token on start)
   │   ├─ UI thread:   Core, TabManager, Window (CEF Views, Alloy style), Ipc, MemManager, NetController
   │   ├─ IO thread:   cache request handler (tee / serve / revalidate), Prefetcher
   │   ├─ rb-store:    SQLite profile DB, session, settings writes
   │   ├─ rb-cache:    all cache file I/O (CacheStore)
   │   └─ rb-net:      probes, scoring, helper pipe, Xray start-up waits
   ├─ renderer processes (Chromium sandbox, untrusted integrity, site isolation as in Chromium)
   ├─ GPU / network / storage utility processes (Chromium)
   ├─ bin\xray\xray.exe          child of the browser, job object "kill on close", config via stdin
   └─ rb_netsvc.exe  (src/svc)   the ONLY privileged process: supervises winws2, named pipe, pinned hashes
```

`rb_core` (src/core) is a static library with no CEF dependency. It holds every piece of logic that can be
unit-tested without a browser: cache store, HTTP cache policy, HLS parser, buffer policy, memory policy,
metrics, profile DB, settings, proxy URI/subscription parsers, Xray config generator, zapret strategy
parser/validator, DNS wire format, probes, scoring, mode planner, update signature/manifest/apply.
`src/app` is the thin CEF integration around it.

| Directory | Contents |
|---|---|
| `src/core/common` | utf-8, SHA-256 (CNG), base64, atomic file write, file-name sanitiser, log |
| `src/core/cache`, `media` | Unified cache store, HTTP policy, HLS playlists, buffer budget |
| `src/core/mem` | process/system metrics, tab lifecycle policy |
| `src/core/store` | `ProfileDb` (history, bookmarks, downloads, session, kv), `Settings` |
| `src/core/net` | proxy profiles, Xray config, zapret strategies, DNS, probes, scoring, mode planner, DPAPI, hash pins |
| `src/core/update` | ECDSA P-256 signatures, manifest, package verification, staging |
| `src/app` | browser process and renderer glue (see below) |
| `src/svc` | privileged helper |
| `src/ui` | the browser's own pages (HTML/CSS/JS, no framework) |
| `tests/unit`, `tests/integration` | 72 unit tests; CDP-driven tests against the real browser |

## Principles and how they are applied

- **Reuse before rewrite.** Chromium does rendering, networking, TLS, sandboxing, DoH, downloads, page freezing.
  Xray-core does the proxy protocols, zapret2/winws2 the DPI work, Flowseal the presets, SQLite the indexes.
  The project's own code is the glue and the parts nobody ships: the unified cache, the memory policy,
  the network control centre.
- **Native integration, not userscripts.** Page freezing is `Page.setWebLifecycleState` through
  `CefBrowserHost::ExecuteDevToolsMethod`; caching is `CefResourceRequestHandler` + `CefResponseFilter` +
  `CefResourceHandler`; proxy/DNS are Chromium preferences. One exception, stated openly: the renderer
  installs a ~10-line counter around `RTCPeerConnection` and a contenteditable `input` listener in each
  web frame, because CEF exposes no API for "this page holds a WebRTC connection / has unsaved edits".
- **Local first, lazy, least privilege.** No accounts, sync, AI, ads or telemetry; background networking,
  component updates and pings are switched off. Restored tabs have no renderer until activated; the
  vertical-tab sidebar view exists only in vertical mode; Xray runs only in proxy mode; the helper only
  in DPI mode. The browser refuses to run without the sandbox and never runs elevated.
- **One settings system, one lifecycle, one diagnostics log.** `rb::store::Settings` (typed, validated,
  observable, `settings.json`) is read by every module; `Core::Start/BeginShutdown/Stop` orders start and
  stop; everything logs to `logs/browser.log` through `rb::Log`.

## Browser shell

A frameless CEF Views window (`window.cc`) with a vertical box layout: an HTML top bar (`rb://app/shell.html?role=top`,
84 px, or 46 px in vertical mode), then a horizontal row with the optional sidebar view (`role=side`) and a
fill-layout panel that holds one `CefBrowserView` per loaded tab (only the active one visible).
The shell is the browser's own design: pill tabs that show lifecycle state (frozen, unloaded, media,
protected, private), an address capsule with a security chip, and two live chips — network mode and
memory — that open ProxyHead and the Resource Control Center.

- `tabs.cc` — tab model: create / adopt popup / activate / move / close / discard / freeze / lazy restore.
  A tab's browser is destroyed by destroying its view (in CEF Views `CloseBrowser` alone would close the window).
- `client.cc` — `TabClient` (display, load, life span, request, context menu, keyboard, permission, find)
  and `UiClient` (shell views, locked to `rb://app`).
- `ipc.cc` — `CefMessageRouter` handler. `window.cefQuery` is created only in `rb://app/` frames; the browser
  side checks the frame URL again. Commands are JSON `{cmd, args}`; events go back with `__rbEvent`.
- `scheme.cc` — `rb://app/<file>` serves `ui/` with a strict CSP; `rb://cache/<id>` streams cache entries
  to the gallery only. Web content can neither navigate to nor embed `rb://`.
- Internal pages: `about:home`, `history`, `bookmarks`, `downloads`, `settings`, `resources`,
  `mediagallery`, `proxyhead`, `about`. The address bar shows the `about:` alias of `rb://app/<name>.html`
  (Chromium reserves the real `about:` scheme).
- Profiles: every profile is its own process tree and data directory (`--profile=<name>`).
- Private tabs share one in-memory request context; they are excluded from history, session, cache and prefetch.
- Session: snapshot (URL, title, pin, protection, scroll, navigation list) is saved 2 s after any change
  and before shutdown, restored lazily. Themes: system/light/dark + accent through CSS variables.

## Adaptive Memory Manager

`mem_manager.cc` runs every 5 s:
1. every frame of every loaded, non-frozen tab answers a probe (playing media, audible, unsaved form,
   WebRTC, scroll position, renderer pid — including out-of-process iframes);
2. every process of the browser is measured once: private bytes, working set, CPU, GPU dedicated memory
   (PDH `GPU Process Memory`), plus system available RAM and commit;
3. `rb::mem::Evaluate` (pure, property-tested) classifies each tab — Active, Background, Frozen, Discarded,
   Protected, Media — and returns at most one action with a human-readable reason;
4. Freeze = real page-lifecycle freeze; Discard = destroy the renderer, keep the tab (URL, title, scroll,
   navigation list), reload on activation.

Protected and Media tabs (video, audio, camera/microphone, WebRTC, active download, unsaved form, DevTools,
manual protection) are never frozen or discarded at any pressure level. Pressure levels come from
available physical RAM and free commit. There is no working-set trimming anywhere (a test greps for it).

## Unified Cache & Media Engine

Two different things, kept apart on purpose:

- **Chromium's HTTP cache** keeps HTML, scripts, styles, fonts. Untouched.
- **The unified cache** (`rb::cache::CacheStore`, `cache_engine.cc`) owns images, video, audio, documents
  and archives. For image and media requests Chromium's cache is disabled per request
  (`UR_FLAG_DISABLE_CACHE`), so those bytes exist once.

Store: one SQLite index (WAL); L2 = content-addressed blobs `blobs/xx/<sha256>` (deduplicated, ref-counted)
and byte-range segments for partial media; L1 = byte-bounded RAM LRU of media chunks that shares the very
buffers being written to disk (no second copy). TTL from `Cache-Control`/`Expires`/heuristics, LRU + TTL
eviction under a disk limit, pinning, integrity verification, `MoveOut`.

Request path (IO thread, file work on `rb-cache`):
1. fresh entry (or a covered byte range) → answered by `CacheServeHandler`, nothing goes to the network;
2. stale entry with a validator → `If-None-Match`/`If-Modified-Since` added; on `304` the entry is
   refreshed and the load restarted so it is served from the cache;
3. otherwise the response passes through a tee filter into the store when `EvaluatePolicy` allows it:
   never for private tabs, `no-store`, `Set-Cookie`, authenticated or `Vary`-dependent responses.
   A cancelled media transfer still leaves a valid segment.

**Media buffer ≠ HTTP cache.** Media segments without freshness headers get a 6-hour media-buffer lifetime
(unless the server says `no-cache`); HLS playlists are parsed but never stored (live playlists change).

Prefetcher (`Prefetcher`, IO thread): for progressive media it downloads missing byte ranges ahead of the
play position in 4 MB chunks, skipping what the player's own connection is already bringing; for HLS VOD
playlists it downloads the next segments. `rb::media::ComputeBudget` turns the mode (Economy, Balanced,
Extended, Full Video, Adaptive), measured throughput / RTT / loss / parallel requests, free RAM, free
commit and cache/disk space into: prefetch yes/no, seconds and bytes ahead, parallelism, L1 size, MSE limits.
MSE `SourceBuffer` limits are Chromium start-up switches (`--mse-video-buffer-size-limit-mb`), so that part
of a mode change applies after a restart. Streams marked with a DRM key method are never prefetched.

## about:mediagallery

Reads the same index: previews (served from the cache, no network), search, kind filter, site filter and
grouping, sorting, metadata, local playback, pinning, clearing. Complete files and partial segment sets are
shown differently. The main action is **MOVE**: re-hash the blob against the index, rename it into the
chosen folder (same volume) or copy → fsync → re-hash → rename → delete original (other volume); never
overwrites (`name (2).ext`), names from `Content-Disposition`/URL/MIME; busy or incomplete entries are
refused; any failure leaves the cache exactly as it was; a deduplicated blob leaves with all its URLs.

## ProxyHead — Network Control Center

Four separate concepts, never mixed silently:

| Concept | Implementation | Scope |
|---|---|---|
| Direct | Chromium proxy pref `direct` (system proxy is ignored on purpose) | — |
| Proxy | Xray-core child process, local SOCKS5 + HTTP on 127.0.0.1, browser proxy pref `socks5://127.0.0.1:port` | this browser only |
| DPI bypass | winws2 (zapret2) + WinDivert, run by `rb_netsvc.exe` | whole system while on |
| DNS | Chromium DoH in `secure` mode, or system DNS | this browser |
| VPN | not implemented; a system VPN works independently and is labelled as such | — |

- `rb::net::Plan` is the single mode state machine: Proxy and DPI are mutually exclusive, a failed start
  never ends in Direct unless Direct was requested (property-tested over all transitions).
- **Fail closed.** In proxy mode the proxy preference is set before Xray starts and stays if Xray dies:
  connections fail, nothing goes direct. Auto-recovery restarts the same profile with back-off.
  WebRTC is limited to proxied transports, speculative DNS/preconnect is off, QUIC is disabled at start-up
  when proxy mode is configured. `socks5://` means host names are resolved by the proxy.
- Profiles: VLESS (TCP/WS/gRPC/XHTTP/HTTPUpgrade, TLS/REALITY), Shadowsocks, SOCKS5, HTTP from URIs, base64
  subscriptions or Xray JSON. Secrets are stored through DPAPI; the Xray config is piped to stdin and
  never written to disk. Each profile has a local score (reachability, speed, latency, stability).
- Zapret2: Flowseal preset library (26 presets), strategy editor, validator built from winws2's option
  list, JSON import/export, history, automatic evaluation (apply → probe targets → score → keep the best
  or roll back).
- DNS: provider table (`resources/dns_providers.json`: Cloudflare, AdGuard, Quad9, Control D, NextDNS,
  GeoHide, custom), DoH probing and ranking ("adaptive"), no fallback to system DNS in DoH mode.
- Monitoring probes run only in Proxy/DPI mode (no background traffic in Direct). The request handler feeds
  `NetMeter` with real transfer timings; its throughput/RTT/loss snapshot drives the media budget.

## Security

- Chromium sandbox, TLS verification (certificate errors are never bypassed) and site isolation are left
  as shipped. The process exits if the sandbox is unavailable.
- Started with an administrator token (UAC off, "Run as administrator") the browser re-launches itself
  with a restricted medium-integrity token (`CreateRestrictedToken(LUA_TOKEN)`, user as owner) and exits.
- Privilege separation: only `rb_netsvc.exe` is elevated. It serves one browser process (verified image
  path and pid), over a pipe with a user-only ACL and a medium integrity label, accepts start/stop/status,
  starts only a binary whose SHA-256 matches the pin, with arguments that pass the validator and stay
  inside the bundled directory. No service, no autostart, no MTU or driver-signature changes.
- Secrets: DPAPI (current user). Third-party executables: hash-pinned (`src/core/net/pins.h`).
- Updates: manifest signed with ECDSA P-256 (CNG), package pinned by size and SHA-256, verified at download
  and again by the launcher before files are swapped; no update server is contacted unless configured.

## Source changes to CEF/Chromium

None. Everything uses the public CEF API. What that costs is listed in `MVP_REPORT.md` (YouTube buffer
depth, DoT, proprietary codecs).
