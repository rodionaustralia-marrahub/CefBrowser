# Brief B — ProxyHead core (Xray, Zapret2, DNS), secrets, signed updates

Read `docs/briefs/COMMON.md` first. Your directories: `src/core/net/`, `src/core/update/`, `tools/rb_sign/`,
tests `tests/unit/net_*.cc`, `tests/unit/update_*.cc`. BUILD = `build\codex-b`, AREAS = `net;update`.

Reference material already on disk (read-only, do not execute anything from it):
- `third_party/ref/winws2-help.txt` — full option list of winws2 v1.0.7 (zapret2).
- `third_party/bin/flowseal/*.bat` — Flowseal presets for winws2 (MIT). `general.bat` is the canonical shape.
- `third_party/bin/flowseal/lists`, `lua`, `bin` — files the presets reference.

The product rule that shapes everything: proxy, VPN, DPI bypass and DNS are DIFFERENT things and are never
mixed silently. No hidden fallback to a direct connection, no DNS leaks, no two modes active at once.

## 1. `net/secrets.h` — DPAPI
`std::optional<std::string> Protect(std::string_view plain)` / `Unprotect(std::string_view blob)` using
`CryptProtectData` (current user scope, fixed optional-entropy string, `CRYPTPROTECT_UI_FORBIDDEN`), output
base64 with a `dpapi:v1:` prefix. `bool IsProtected(s)`.

## 2. `net/proxy_profile.h`
```
enum class Protocol { Vless, Shadowsocks, Socks5, Http };
struct ProxyProfile { std::string id, name; Protocol protocol; std::string address; int port;
  std::string user;      // VLESS uuid / SS method / socks,http user
  std::string secret;    // SS password / socks,http password (plain in memory only)
  std::map<std::string,std::string> params; // security, sni, fp, pbk, sid, spx, type, path, host, serviceName, flow, alpn, encryption, headerType, mode …
  std::string source;    // "manual", "uri", "json", "subscription:<url>"
};
```
- `ParseProxyUri(uri, &err)`: `vless://uuid@host:port?params#name`; `ss://` in SIP002 form
  (`base64url(method:password)@host:port#name`, also plain `method:password@…`) and the legacy fully-base64
  form; `socks://`, `socks5://` (userinfo plain or base64 `user:pass`), `http://`, `https://`. IPv6 literals in
  brackets, percent-encoded names, missing/invalid port and bad UUIDs rejected with a clear error.
- `ToUri(profile)` (round-trips everything it parsed).
- `ParseSubscription(body, source_url)` → `{ std::vector<ProxyProfile> profiles; int skipped; std::vector<std::string> errors; }`.
  Body may be base64 (std or url-safe, with or without padding/newlines) or plain text, one URI per line;
  unsupported schemes (vmess, trojan, hysteria2, …) are counted in `skipped`, not errors.
- `ParseXrayJson(json_text, &err)` → profiles from an Xray config's `outbounds` (vless, shadowsocks, socks,
  http; skip freedom/blackhole/dns) or from a single outbound object, including `streamSettings`
  (network tcp/ws/grpc/xhttp/httpupgrade, security tls/reality with serverName, fingerprint, publicKey,
  shortId, spiderX, alpn; ws path/host; grpc serviceName).
- `nlohmann::json ToJson(profile, bool protect_secrets)` / `FromJson(json, &err)` for storage: with
  `protect_secrets` the `secret` field AND the VLESS uuid are stored through `secrets::Protect`; FromJson
  transparently unprotects. A stored profile must never contain a plain secret (test this by searching the dump).
- `std::string Redacted(profile)` — one-line description safe for logs (no uuid/password/pbk/sid).

## 3. `net/xray_config.h`
`std::string BuildXrayConfig(const ProxyProfile&, const XrayOptions&)` with
`XrayOptions { int socks_port; int http_port; std::string log_level = "warning"; }`. Requirements:
- inbounds: SOCKS5 (udp enabled) and HTTP, both listening on `127.0.0.1` only, sniffing enabled
  (http, tls, quic) with `routeOnly`.
- outbounds: the profile (tag `proxy`) and `blackhole` (tag `block`). NO `freedom` outbound at all:
  if the proxy is down traffic fails — fail-closed, no direct fallback.
- routing: everything → `proxy`; `geoip:private` and localhost are NOT special-cased to direct (there is no
  direct); block `bittorrent` protocol only if trivial, otherwise nothing extra.
- DNS: no `dns` section pointing at the ISP; hostnames are resolved by the remote side (domainStrategy
  `AsIs`), so nothing is resolved locally for proxied connections.
- correct `streamSettings` for tcp/raw + tls, tcp/raw + reality (+ `flow: xtls-rprx-vision`), ws + tls,
  grpc + tls/reality, xhttp, httpupgrade; shadowsocks method/password; socks/http user/pass.
Also `bool ValidateForXray(const ProxyProfile&, std::string* err)` (e.g. reality without pbk, vision flow on
ws, unknown SS method).

## 4. `net/zapret.h` — winws2 strategies
```
struct Strategy { std::string id, name, source /* "flowseal:<file>", "user", "import" */;
                  std::vector<std::string> args;   // exactly what goes on the winws2 command line
                  std::string notes; int64_t created; };
struct Issue { enum Severity { Error, Warning } severity; int arg_index; std::string message; };
```
- `ParseFlowsealBat(text, file_name, const BatVars&, &err)`: find the `start "…" /min "%BIN%winws2.exe" …`
  command, join `^` line continuations, split respecting quotes, substitute `%BIN%`, `%LISTS%`, `%LUA%`,
  `%GameFilter%`, `%GameFilterTCP%`, `%GameFilterUDP%`, `%~dp0` from `BatVars` (when the game filter vars are
  empty, a port list like `443,%GameFilterTCP%` must not end with a dangling comma, and a `--filter-tcp=`
  profile that becomes empty is dropped together with its `--new`). Result args contain no batch syntax.
- `LoadFlowsealLibrary(dir, BatVars)` → all presets in a directory (name = file name without `.bat`).
- `Validate(const Strategy&, const ValidateContext&)` → issues. Build the option table from
  `third_party/ref/winws2-help.txt` semantics (embed the table in code; do not read the file at run time):
  unknown option (Error); option that needs a value given without one / value given to a flag;
  port lists and ranges (`[~]a[-b]`, comma separated) well-formed and within 1..65535; file-valued options
  (`--hostlist`, `--hostlist-exclude`, `--ipset`, `--ipset-exclude`, `--lua-init=@file`, `--blob=name:@file`
  and the like) must exist when `ValidateContext::check_files` is set, `@`-prefix and quotes handled;
  `--new` at the very start/end or doubled (Warning); a profile with no `--filter-*`/`--template`/`--import`
  (Warning); no `--wf-*` capture filter at all (Error: nothing would be intercepted) ; `--lua-desync`
  without any `--lua-init` (Error). REFUSE (Error) anything that leaves the "packet strategy" lane:
  `--daemon`, `--pidfile`, `--user`, `--uid`, `--chdir`, and any attempt to change MTU.
- `std::string ToCommandLine(const Strategy&, exe_path)` with correct Windows quoting, and
  `ExportJson(strategies)` / `ImportJson(text, &err)` (versioned envelope `{ "format": "rb-zapret-strategies", "version": 1, … }`;
  imported strategies get new ids and `source = "import"`).
- `class StrategyHistory`: an append-only JSON-lines log (`Record{ts, strategy_id, name, action{applied,
  rolled_back, evaluated, failed}, score, detail}`) with `Append`, `Last(n)`, `LastGood()` (most recent
  `applied` that was not followed by `rolled_back`/`failed`) — used for automatic rollback.
- `struct EvalSample { std::string target; bool ok; double ms; }` and
  `double ScoreStrategy(const std::vector<EvalSample>&)` (0..100: reachability dominates, latency breaks ties)
  plus `bool ShouldRollback(double new_score, double previous_score)` (rollback when the new strategy is
  clearly worse: lower by more than 10 points, or reachability lost on a target that worked before — pass
  both sample sets to an overload).

## 5. `net/dns.h`
- `struct DnsProvider { std::string id, name, doh_template, dot_host; std::vector<std::string> bootstrap_ips;
  bool needs_config_id; std::string notes; }`, `LoadProviders(json_text, &err)` (the integrator ships the
  JSON), `std::string ApplyConfigId(const DnsProvider&, id)` (NextDNS / Control D style `{id}` placeholder).
- `bool ValidateDohTemplate(url, &err)`: https only, host present, no credentials, no fragment, optional
  `{?dns}` suffix, no plain-IP http. `bool ValidateDotHost(host, &err)`.
- DNS wire format: `std::string BuildQuery(name, uint16_t qtype, uint16_t id)` and
  `ParseResponse(bytes)` → `{ bool ok; int rcode; std::vector<std::string> addresses; uint32_t min_ttl; }`
  (A and AAAA, name compression handled, CNAME chains skipped, malformed input rejected without reading out
  of bounds — fuzz it in a test with truncated/garbage buffers).
- `DohProbeResult ProbeDoh(doh_template, name, timeout_ms, proxy /* "" or "host:port" HTTP proxy */)` using
  WinHTTP POST `application/dns-message`; result `{ ok, http_status, rcode, ms, addresses, error }`.
  (Network code: compile it, unit-test only its pure parts.)
- `std::vector<RankedProvider> Rank(const std::vector<ProbeSample>&)` — adaptive choice: unreachable last,
  then by EWMA latency with a stability penalty for failures.

## 6. `net/probe.h` and `net/scoring.h`
- `HttpProbeResult HttpProbe(url, proxy /* "" or "host:port" */, timeout_ms, max_bytes)` via WinHTTP:
  `{ ok, status, connect_ms, ttfb_ms, total_ms, bytes, kbps, error }`. With a proxy given WinHTTP must be told
  explicitly (WINHTTP_ACCESS_TYPE_NAMED_PROXY); with "" it must use NO proxy (not the system one).
- `PingResult Ping(host_or_ip, count, timeout_ms)` via `IcmpSendEcho` → sent, received, loss_pct, avg_ms.
- `struct ProfileStats { int samples; double ewma_latency_ms, ewma_kbps, success_rate /*EWMA 0..1*/; int consecutive_failures; int64_t last_ok, last_fail; }`,
  `void Update(ProfileStats&, const HttpProbeResult&, int64_t now)`, `double Score(const ProfileStats&)`
  (0..100 from reachability, speed, latency, stability; untested profiles score 0 and sort last),
  JSON (de)serialisation.
- `struct NetQuality { double throughput_kbps, rtt_ms, loss_pct; }` and a small thread-safe
  `class NetMeter` the browser feeds with (bytes, duration_ms, ttfb_ms) per finished request and ping results;
  `NetQuality Snapshot()` returns sliding-window values (last 30 s throughput = max over 1-second buckets of
  bytes/s, median TTFB as the RTT proxy). This is what feeds the media engine.

## 7. `net/mode.h` — the single state machine
`enum class NetMode { Direct, Proxy, Dpi }` plus an independent `DnsChoice { System, Doh(template) }`.
`struct ModeRequest`, `struct ModeDecision { bool allowed; std::string reason; std::vector<std::string> steps; }`
`ModeDecision Plan(current_state, request)`: Proxy and Dpi are mutually exclusive (switching must stop the
other first, expressed as ordered steps like "stop-dpi", "start-xray", "set-proxy", "disable-quic-hint");
Proxy without a valid profile → not allowed; Dpi without a validated strategy → not allowed; DoH together
with Proxy → allowed but with an explicit note that proxied hostnames are resolved by the proxy server, DoH
only covers what Chromium resolves locally; a failed start NEVER yields a plan that ends in Direct unless the
request itself asked for Direct (no hidden fallback) — test this property over all transitions.

## 8. `update/` — signed updates (ECDSA P-256 + SHA-256 through CNG/BCrypt, no extra libraries)
- `update/sig.h`: `GenerateKeyPair(&priv_b64, &pub_b64)`, `Sign(priv_b64, data) → sig_b64`,
  `Verify(pub_b64, data, sig_b64) → bool` (BCRYPT_ECDSA_P256, raw r||s signature, BCRYPT_ECCPUBLIC_BLOB).
- `update/manifest.h`: manifest JSON `{ "product": "CefBrowser", "version": "0.1.1", "channel": "stable",
  "url": "...zip", "size": n, "sha256": "…", "notes": "…", "published": unix }` carried in an envelope
  `{ "manifest": "<exact json text>", "sig": "<b64>" }` — the signature covers the exact manifest text.
  `ParseAndVerify(envelope_text, pub_b64, &manifest, &err)`; `int CompareVersions(a, b)` (numeric dotted);
  `bool IsNewer(manifest, current_version)`; reject product mismatch, non-https url (allow
  `http://127.0.0.1` and `http://localhost` only when `allow_loopback_http` is passed, for tests),
  malformed sha256, downgrade.
- `update/apply.h`: `bool VerifyPackage(zip_path, manifest, &err)` (size + sha256) and
  `StagePackage(zip_path, staging_dir, &err)` which records `pending.json` (version, zip path, sha256) for the
  launcher to apply on next start; `ReadPending`, `ClearPending`.
- `tools/rb_sign/main.cc` (links rb_core): `rb_sign genkey <priv-file> <pub-file>`,
  `rb_sign sign <priv-file> <manifest.json> <envelope-out.json>`, `rb_sign verify <pub-file> <envelope.json>`.
  It is built by the existing CMake rule when the file exists (your BUILD dir builds it via target `rb_sign`).

## Tests you must write (minimum)
DPAPI round trip + tamper failure; every URI form above incl. bad inputs; ToUri round trip; subscription
base64/plain/mixed/unsupported; Xray JSON import; stored JSON has no plain secret; BuildXrayConfig for each
transport parses as JSON, has only 127.0.0.1 listeners, has no `freedom` outbound; Flowseal parser on ALL
`third_party/bin/flowseal/*.bat` files when that directory exists (every preset parses, validates with
`check_files` against the real lists/lua dirs with zero Errors, contains no `%` or `^`) — skip with "SKIPPED"
if the directory is absent; validator negative cases (each rule); command-line quoting; import/export;
history + LastGood + rollback decision; DNS template validation, wire build/parse with compression and fuzz;
ranking; scoring monotonicity; NetMeter window; mode planner exhaustive transition property; signature
sign/verify/tamper (data, sig, wrong key); manifest verify, downgrade, product mismatch, bad url; package
verify + staging.
