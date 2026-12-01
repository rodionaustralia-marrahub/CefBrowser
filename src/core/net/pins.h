// SHA-256 pins of the third-party executables the browser is willing to start.
// Sources and licences: DEPENDENCIES.md. A binary whose hash differs is never executed.
#pragma once

namespace rb::net::pins {
// Xray-core v26.11.9 windows-64 (MPL-2.0)
inline constexpr char kXrayExe[] = "1ca7a2cf61ba2c5d20b21a80d405b57933939751081cb289f07bd8ddf7cc3185";
// zapret2 v1.0.7 windows-x86_64 (MIT) and WinDivert 2.2.x (LGPL-3.0), identical to the Flowseal bundle
inline constexpr char kWinws2Exe[] = "9f25492575ff7c3f9e0d6211daac85704c309a0ca695423f0276d9ebde3156aa";
inline constexpr char kWinDivertDll[] = "16abd6a029e65557c6a309bea7b13bf81fff4e193567582e1cddbf6719f323e0";
inline constexpr char kWinDivertSys[] = "8da085332782708d8767bcace5327a6ec7283c17cfb85e40b03cd2323a90ddc2";
inline constexpr char kCygwinDll[] = "103104a52e5293ce418944725df19e2bf81ad9269b9a120d71d39028e821499b";
// Named pipe of the privileged helper: \\.\pipe\rb-netsvc-<browser pid>
inline constexpr wchar_t kHelperPipePrefix[] = L"\\\\.\\pipe\\rb-netsvc-";
}  // namespace rb::net::pins
