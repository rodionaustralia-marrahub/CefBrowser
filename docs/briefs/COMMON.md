# Common rules for every implementation brief in this folder

Project: `C:\Dev\CefBrowser` — a CEF-based Windows x64 browser ("CEF Browser — Resilient Browser MVP v0.1").
You implement one area of `rb_core`, the CEF-independent static library. Another engineer integrates it into
the CEF app afterwards, so the public headers are the product: keep them small, documented and stable.

Hard rules
- C++20, MSVC, Windows only. Allowed dependencies: C++ standard library, Win32 / CNG / WinHTTP / DPAPI,
  SQLite (`#include "sqlite3.h"`), nlohmann/json (`#include "json.hpp"`), and `src/core/common/util.h`
  (read it first; reuse its helpers instead of rewriting them). No other third-party code. No CEF headers.
- Touch ONLY the directories your brief lists. Other areas are being written by other people at the same time.
  Do not edit `CMakeLists.txt`, `src/core/common/*`, `tests/unit/main.cc`, `tests/unit/test.h`.
  If you need a helper that belongs in `common`, put it in your own area and mention it in your report.
- Sources are globbed: any `.cc`/`.h` you add under `src/core/<area>/` is compiled into `rb_core`; any
  `tests/unit/<area>_*.cc` is compiled into `rb_tests`. Include paths: `src/core` (so `#include "cache/x.h"`).
- Namespace `rb::<area>`. No exceptions across the public API (return bool / optional / status enums and
  an error string). No global mutable state except what the brief asks for. Thread safety as stated per class.
- No stubs, no TODO placeholders, no fake results. If something cannot be done, leave it out and say so in the
  report. Never weaken a check to make a test pass.
- Tests use the tiny harness in `tests/unit/test.h` (`TEST(name) { CHECK(..); CHECK_EQ(a,b); }`,
  `rbtest::TempDir("name")` gives a fresh directory). Test names must start with your area prefix.
  Tests must not touch the network or anything outside the temp dir, and must never contain real credentials.
- Do not run `git commit`, do not switch branches, do not download anything, do not install anything,
  do not start or stop Windows services or drivers.

Build and test (use your own build directory, given in the brief as BUILD and AREAS):
```
cmd /c "\"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat\" >nul && cmake -S . -B BUILD -G Ninja -DCMAKE_BUILD_TYPE=Release -DRB_BUILD_APP=OFF -DRB_AREAS=AREAS && cmake --build BUILD --target rb_tests"
BUILD\rb_tests.exe
```
Run the tests from the repository root (they create `tests\tmp`). Finish only when your tests pass with zero
compiler warnings in your own files at /W3.

Final report (plain text, under 60 lines): files added, public API summary (header by header), test count and
result, anything you could not do and why, any assumption the integrator must know.
