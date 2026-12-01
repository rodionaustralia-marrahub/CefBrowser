# Builds the portable Windows x64 distribution from a finished build:
#   dist\CefBrowser-<version>-win64\  +  .zip  +  SHA256SUMS.txt
# Reproducible inputs: tools\fetch-deps.ps1 (pinned hashes) -> tools\build.ps1 -> this script.
# -Release: the build carries the production update key (tools\build.ps1 -Release).
param([string]$Version = '0.3.0', [switch]$Release)
$ErrorActionPreference = 'Stop'
# Windows' own bsdtar: Git's GNU tar (first in PATH on CI runners) cannot read or write zip.
Set-Alias tar "$env:SystemRoot\System32\tar.exe"
$root = Split-Path $PSScriptRoot -Parent
$out = "$root\build\app\out"
if (-not (Test-Path "$out\CefBrowser.exe")) { throw 'build first: tools\build.ps1' }
$name = "CefBrowser-$Version-win64"
$dist = "$root\dist\$name"
if (Test-Path $dist) { Remove-Item $dist -Recurse -Force }
New-Item -ItemType Directory -Force $dist | Out-Null
robocopy $out $dist /E /XF *.map *.lib *.exp *.pdb *.ilk /XD data /NFL /NDL /NJH /NJS /NP | Out-Null
if ($LASTEXITCODE -ge 8) { throw "robocopy failed ($LASTEXITCODE)" }
Set-Content "$dist\portable.flag" 'Portable mode: user data lives in the "data" folder next to this file.' -Encoding utf8

$lic = "$dist\licenses"
New-Item -ItemType Directory -Force $lic | Out-Null
Copy-Item "$root\third_party\cef\LICENSE.txt" "$lic\CEF-LICENSE.txt"
Copy-Item "$root\third_party\cef\CREDITS.html" "$lic\Chromium-CREDITS.html"
Copy-Item "$root\third_party\bin\xray\LICENSE" "$lic\Xray-core-LICENSE.txt"
Copy-Item "$root\third_party\bin\flowseal\LICENSE.txt" "$lic\zapret2-Flowseal-LICENSE.txt"
# Field tester for the DPI mode (optional: tools\build-tester.ps1)
if (Test-Path "$root\build\tester\tester.exe") {
  Copy-Item "$root\build\tester\tester.exe" $dist
  Copy-Item "$root\build\tester\Node-LICENSE.txt" "$lic\Node-LICENSE.txt"
}
Copy-Item "$root\DEPENDENCIES.md" "$dist\DEPENDENCIES.md"
foreach ($d in 'ARCHITECTURE.md', 'MVP_REPORT.md', 'TEST_REPORT.md') { if (Test-Path "$root\$d") { Copy-Item "$root\$d" $dist } }
$keyNote = if ($Release) { 'Обновления проверяются по боевому ключу выпуска (keys\update_release.pub в репозитории).' } else { 'Обновления подписаны ТЕСТОВЫМ ключом; для выпуска ключ нужно заменить (см. MVP_REPORT.md).' }
@"
CefBrowser — Resilient Browser MVP $Version (Windows x64, портативная сборка)

Запуск: CefBrowser.exe. Данные хранятся в папке data рядом с программой.
Браузер не работает с правами администратора: при таком запуске он сам перезапускается без них.

Внутренние страницы: about:proxyhead (сеть), about:resources (память), about:mediagallery (кэш),
about:settings, about:history, about:bookmarks, about:downloads.

Режим обхода DPI запускает bin\flowseal\bin\winws2.exe с драйвером WinDivert через rb_netsvc.exe
и требует прав администратора (запрос UAC). Службы и автозапуск не устанавливаются.

tester.exe — полевая проверка режима обхода DPI в сети, где блокировки есть (Z6, Z7). Закройте браузер,
запустите tester.exe, согласитесь на запрос UAC и введите y. Тест идёт не дольше 15 минут: снимает состояние
сети, проверяет цели напрямую, загружает драйвер WinDivert (подпись, версия и SHA-256 проверяются), пропускает
реальный трафик через winws2, оценивает пресеты, проверяет откат, обычную и аварийную остановку, выгружает
драйвер и сравнивает сеть до и после. Использует отдельный профиль tester-data, ваш профиль data не трогает.
Результаты: tester-results\<время>\ (в них есть локальные IP-адреса и DNS машины). Ключи: --dry (без драйвера,
только цели напрямую), --limit=<секунд>, --candidates=<сколько пресетов оценивать>, --yes, --no-pause.
Файл не подписан: SmartScreen или антивирус могут спросить подтверждение.

$keyNote
Ограничения и результаты проверок: MVP_REPORT.md, TEST_REPORT.md.
"@ | Set-Content "$dist\README-RU.txt" -Encoding utf8

# Every shipped executable must match its pin or be ours.
$pins = Get-Content "$root\src\core\net\pins.h" -Raw
foreach ($f in 'bin\xray\xray.exe', 'bin\flowseal\bin\winws2.exe', 'bin\flowseal\bin\WinDivert.dll', 'bin\flowseal\bin\WinDivert64.sys', 'bin\flowseal\bin\cygwin1.dll') {
  $h = (Get-FileHash "$dist\$f").Hash.ToLower()
  if ($pins -notmatch $h) { throw "$f does not match a pinned hash" }
}

$zip = "$root\dist\$name.zip"
if (Test-Path $zip) { Remove-Item $zip }
Push-Location "$root\dist"
tar -a -cf "$name.zip" $name
Pop-Location
$sums = @("$((Get-FileHash $zip).Hash.ToLower())  $name.zip")
Get-ChildItem $dist -Recurse -File | Sort-Object FullName | ForEach-Object { $sums += "$((Get-FileHash $_.FullName).Hash.ToLower())  $($_.FullName.Substring($dist.Length + 1))" }
$sums | Set-Content "$root\dist\SHA256SUMS.txt" -Encoding ascii
"{0}  {1:N0} MB zip, {2} files, folder {3:N0} MB" -f $name, ((Get-Item $zip).Length / 1MB), (Get-ChildItem $dist -Recurse -File).Count, ((Get-ChildItem $dist -Recurse -File | Measure-Object Length -Sum).Sum / 1MB)
