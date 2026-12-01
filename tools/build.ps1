# Reproducible build entry point.  tools\build.ps1 [-Target rb_tests] [-NoApp] [-Release]
# -Release compiles in the production update key (keys\update_release.pub); without it the test key stays.
param([string]$Target = 'all', [switch]$NoApp, [string]$Config = 'Release', [switch]$Release)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'MSVC build tools not found' }
$vcvars = "$vs\VC\Auxiliary\Build\vcvars64.bat"
$bdir = if ($NoApp) { "$root\build\core" } else { "$root\build\app" }
$app = if ($NoApp) { 'OFF' } else { 'ON' }
$key = if ($Release) { "$root\keys\update_release.pub" -replace '\\', '/' } else { '' }
$cmd = "`"$vcvars`" >nul && cmake -S `"$root`" -B `"$bdir`" -G Ninja -DCMAKE_BUILD_TYPE=$Config -DRB_BUILD_APP=$app `"-DRB_UPDATE_KEY_FILE=$key`" && cmake --build `"$bdir`" --target $Target"
cmd /c $cmd
exit $LASTEXITCODE
