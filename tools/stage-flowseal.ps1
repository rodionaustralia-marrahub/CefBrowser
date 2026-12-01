# Copies the Flowseal preset .bat files next to the browser and creates the empty user lists that
# Flowseal's own service.bat would create on first run (the presets reference them).
param([Parameter(Mandatory)][string]$Source, [Parameter(Mandatory)][string]$Dest)
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force $Dest, "$Dest\lists" | Out-Null
Get-ChildItem -LiteralPath $Source -Filter 'general*.bat' | ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination $Dest -Force }
foreach ($n in 'list-general-user.txt', 'list-exclude-user.txt', 'ipset-exclude-user.txt') {
  $p = Join-Path "$Dest\lists" $n
  if (-not (Test-Path -LiteralPath $p)) { Set-Content -LiteralPath $p -Value '' -NoNewline }
}
