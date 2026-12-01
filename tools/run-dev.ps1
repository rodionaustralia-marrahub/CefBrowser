# Starts the dev build with an isolated data directory and (optionally) the loopback test port.
#   tools\run-dev.ps1 -Name t1 -Port 9333 -Fresh -- https://example.com
param([string]$Name = 'dev', [int]$Port = 0, [switch]$Fresh, [string]$Exe = '', [Parameter(ValueFromRemainingArguments)][string[]]$Rest)
$root = Split-Path $PSScriptRoot -Parent
if (-not $Exe) { $Exe = "$root\build\app\out\CefBrowser.exe" }
$data = "$root\tests\tmp\data-$Name"
if ($Fresh -and (Test-Path $data)) { Remove-Item $data -Recurse -Force }
$a = @("--rb-data-dir=`"$data`"")
if ($Port) { $a += "--rb-test-port=$Port" }
if ($Rest) { $a += $Rest }
Start-Process -FilePath $Exe -ArgumentList $a | Out-Null
$data
