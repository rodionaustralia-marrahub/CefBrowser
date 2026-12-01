# Downloads every pinned third-party input and verifies its hash before unpacking.
# Nothing here is executed or installed; see DEPENDENCIES.md for versions and licences.
param([switch]$SkipCef)
$ErrorActionPreference = 'Stop'
# Windows' own bsdtar: Git's GNU tar (first in PATH on CI runners) cannot read or write zip.
Set-Alias tar "$env:SystemRoot\System32\tar.exe"
$root = Split-Path $PSScriptRoot -Parent
$dl = "$root\third_party\_dl"
New-Item -ItemType Directory -Force $dl | Out-Null

function Get-Pinned([string]$Url, [string]$File, [string]$Algo, [string]$Hash) {
  $out = Join-Path $dl $File
  if (-not (Test-Path $out)) { curl.exe -sS -L --fail -o $out $Url; if ($LASTEXITCODE) { throw "download failed: $Url" } }
  $got = if ($Algo -eq 'SHA3_256') {
    python -I -c "import hashlib,sys;print(hashlib.sha3_256(open(sys.argv[1],'rb').read()).hexdigest())" $out
  } else { (Get-FileHash $out -Algorithm $Algo).Hash.ToLower() }
  if ($got -ne $Hash) { Remove-Item $out; throw "$File : $Algo mismatch (got $got, pinned $Hash)" }
  Write-Host "ok  $File"
  return $out
}

# CEF 158.0.6 (Chromium 158.0.8127.89), official Spotify CDN build, BSD-3-Clause
if (-not $SkipCef -and -not (Test-Path "$root\third_party\cef\Release\libcef.dll")) {
  $n = 'cef_binary_158.0.6+g23f1736+chromium-158.0.8127.89_windows64'
  $f = Get-Pinned ("https://cef-builds.spotifycdn.com/" + [uri]::EscapeDataString("$n.tar.bz2")) "$n.tar.bz2" SHA1 'd26c98395260cec5748237018f141dbf79502b5c'
  if ((Get-FileHash $f -Algorithm SHA256).Hash.ToLower() -ne '6395b6c0127389fc83cf65f415ea2eab30f9acc49f2f2f2e8ec693d7599943b7') { throw 'CEF sha256 mismatch' }
  tar -xjf $f -C "$root\third_party"
  Rename-Item "$root\third_party\$n" cef
}

# SQLite 3.54.1 amalgamation, public domain
if (-not (Test-Path "$root\third_party\sqlite\sqlite3.c")) {
  $f = Get-Pinned 'https://sqlite.org/2026/sqlite-amalgamation-3540100.zip' 'sqlite-amalgamation-3540100.zip' SHA3_256 '92281c86e2957f9b9305890f9ac04204caa7b677cc868dc326d942689df28e30'
  tar -xf $f -C $dl
  New-Item -ItemType Directory -Force "$root\third_party\sqlite" | Out-Null
  Copy-Item "$dl\sqlite-amalgamation-3540100\sqlite3.c", "$dl\sqlite-amalgamation-3540100\sqlite3.h" "$root\third_party\sqlite\"
}

# nlohmann/json 3.12.0 single header, MIT
if (-not (Test-Path "$root\third_party\json\json.hpp")) {
  $f = Get-Pinned 'https://github.com/nlohmann/json/releases/download/v3.12.0/json.hpp' 'json.hpp' SHA256 'aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63'
  New-Item -ItemType Directory -Force "$root\third_party\json" | Out-Null
  Copy-Item $f "$root\third_party\json\json.hpp"
}

# Xray-core v26.11.9 windows-64, MPL-2.0
if (-not (Test-Path "$root\third_party\bin\xray\xray.exe")) {
  $f = Get-Pinned 'https://github.com/XTLS/Xray-core/releases/download/v26.11.9/Xray-windows-64.zip' 'Xray-windows-64-v26.11.9.zip' SHA256 '1262522266337b824f07beb8e1375786b437683b3890105469088f8e17e0a69d'
  New-Item -ItemType Directory -Force "$root\third_party\bin\xray" | Out-Null
  tar -xf $f -C "$root\third_party\bin\xray"
}

# zapret2 v1.0.7 (winws2 + WinDivert + lua), MIT. Unpacked only; never installed by this script.
if (-not (Test-Path "$root\third_party\bin\zapret2")) {
  $f = Get-Pinned 'https://github.com/bol-van/zapret2/releases/download/v1.0.7/zapret2-v1.0.7.zip' 'zapret2-v1.0.7.zip' SHA256 '35e14e4e1f345b870c3b87269fa45353efd597241a25304d38375c46b9fd2967'
  tar -xf $f -C "$root\third_party\bin"
  Rename-Item "$root\third_party\bin\zapret2-v1.0.7" zapret2
}

# Flowseal presets at a fixed commit (reference input for the preset importer; licence not declared upstream)
if (-not (Test-Path "$root\third_party\bin\flowseal")) {
  $c = 'fddfee67f0d1a381e8d58c47a89763b4436bf277'
  $f = Join-Path $dl "flowseal-$c.zip"
  if (-not (Test-Path $f)) { curl.exe -sS -L --fail -o $f "https://github.com/Flowseal/zapret-discord-youtube/archive/$c.zip" }
  Write-Host "flowseal archive sha256 $((Get-FileHash $f).Hash.ToLower()) (commit-pinned; GitHub archives are not byte-stable, so the commit id is the pin)"
  tar -xf $f -C "$root\third_party\bin"
  Rename-Item "$root\third_party\bin\zapret-discord-youtube-$c" flowseal
}
Write-Host 'all dependencies present'
