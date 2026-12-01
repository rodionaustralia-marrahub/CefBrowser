# Third-party inputs: versions, hashes, licences

Everything is fetched by `tools/fetch-deps.ps1`, which refuses to unpack a file whose hash differs.
Binaries that the browser starts at run time are checked again against `src/core/net/pins.h` before every start.

| Component | Version | Source | Pin | Licence | Used for |
|---|---|---|---|---|---|
| CEF binary distribution (standard) | 158.0.6+g23f1736, Chromium 158.0.8127.89, windows64 | cef-builds.spotifycdn.com | SHA-1 `d26c98395260cec5748237018f141dbf79502b5c` (from the official index), SHA-256 `6395b6c0127389fc83cf65f415ea2eab30f9acc49f2f2f2e8ec693d7599943b7` | BSD-3-Clause (CEF) + Chromium licences (`CREDITS.html`) | browser engine, sandbox bootstrap |
| CEF release symbols | same build | same | SHA-1 `ea88dd167e7b29b28e96fbbf2119538174483a2d` | same | crash triage only (`tools/dump-stack.py`), not shipped |
| SQLite amalgamation | 3.54.1 | sqlite.org/2026/sqlite-amalgamation-3540100.zip | SHA3-256 `92281c86e2957f9b9305890f9ac04204caa7b677cc868dc326d942689df28e30` (published on sqlite.org) | public domain | cache index, profile database |
| nlohmann/json | 3.12.0 (`json.hpp`) | github.com/nlohmann/json release | SHA-256 `aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63` | MIT | JSON |
| Xray-core | v26.11.9, `Xray-windows-64.zip` | github.com/XTLS/Xray-core release | zip SHA-256 `1262522266337b824f07beb8e1375786b437683b3890105469088f8e17e0a69d` (GitHub release digest); `xray.exe` SHA-256 `1ca7a2cf61ba2c5d20b21a80d405b57933939751081cb289f07bd8ddf7cc3185` | MPL-2.0 | local SOCKS5/HTTP proxy client |
| zapret2 | v1.0.7, `zapret2-v1.0.7.zip` | github.com/bol-van/zapret2 release | zip SHA-256 `35e14e4e1f345b870c3b87269fa45353efd597241a25304d38375c46b9fd2967`; `winws2.exe` `9f25492575ff7c3f9e0d6211daac85704c309a0ca695423f0276d9ebde3156aa` | MIT | DPI bypass engine |
| WinDivert (inside zapret2) | as shipped in zapret2 v1.0.7 | same archive | `WinDivert.dll` `16abd6a029e65557c6a309bea7b13bf81fff4e193567582e1cddbf6719f323e0`, `WinDivert64.sys` `8da085332782708d8767bcace5327a6ec7283c17cfb85e40b03cd2323a90ddc2` (Authenticode signature valid) | LGPL-3.0 | packet interception driver used by winws2 |
| cygwin1.dll (inside zapret2) | as shipped | same archive | `103104a52e5293ce418944725df19e2bf81ad9269b9a120d71d39028e821499b` | LGPL-3.0 | runtime of winws2 |
| Flowseal presets | commit `fddfee67f0d1a381e8d58c47a89763b4436bf277` | github.com/Flowseal/zapret-discord-youtube | commit id (its `bin/` files are byte-identical to zapret2 v1.0.7, verified) | MIT (`LICENSE.txt`) | preset library, host lists, Lua scripts |

Not used: AdGuard DnsLibs and dnsproxy were studied and left out. Chromium already implements DoH with a strict
("secure") mode, which covers the MVP without another process; DoT would need such a helper and is listed as a limitation.

Build tools (not redistributed): Visual Studio Build Tools 2022 17.14 (MSVC), Windows SDK 10.0.26100, CMake 4.4, Ninja, Node 24 and ffmpeg (tests only).

`tester.exe` (field test of the DPI mode, `tools\build-tester.ps1`): a copy of the official signed `node.exe` 24.19.0 (MIT and
bundled licences, `licenses\Node-LICENSE.txt`) with `tools\tester\tester.cjs` injected as a single-executable blob by
postject 1.0.0-alpha.6 (MIT, build-time only, npm integrity `sha512-b9Eb8h2eVqNE8edvKdwqkrY6O7kAwmI8kcnBv1NScolYJbo59XUF0noFq+lxbC1yN20bmC0WBEbDC5H/7ASb0A==`).
The injection invalidates node's signature, so `tester.exe` is unsigned.
