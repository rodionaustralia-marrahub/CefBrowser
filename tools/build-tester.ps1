# Builds build\tester\tester.exe: tools\tester\tester.cjs packed into a copy of node.exe (Node "single executable
# application"), so the field test needs nothing installed on the target machine.
# Inputs: the official signed node.exe of the installed Node 24 and postject (pinned below, fetched by npx from npm).
param([string]$Dist = '')
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$out = "$root\build\tester"
New-Item -ItemType Directory -Force $out | Out-Null
$node = (Get-Command node).Source
if ((Get-AuthenticodeSignature $node).Status -ne 'Valid') { throw "node.exe is not an officially signed build: $node" }
if ((node --version) -notmatch '^v24\.') { throw 'Node 24 expected' }

@{ main = "$root\tools\tester\tester.cjs"; output = "$out\tester.blob"; disableExperimentalSEAWarning = $true
   assets = @{ 'net-snapshot.ps1' = "$root\tools\net-snapshot.ps1"; 'proc-integrity.ps1' = "$root\tools\proc-integrity.ps1" } } |
  ConvertTo-Json | Set-Content "$out\sea-config.json" -Encoding ascii
node --experimental-sea-config "$out\sea-config.json"
if ($LASTEXITCODE) { throw 'sea blob failed' }
Copy-Item $node "$out\tester.exe" -Force
# postject 1.0.0-alpha.6 (MIT), npm integrity sha512-b9Eb8h2eVqNE8edvKdwqkrY6O7kAwmI8kcnBv1NScolYJbo59XUF0noFq+lxbC1yN20bmC0WBEbDC5H/7ASb0A==
npx --yes postject@1.0.0-alpha.6 "$out\tester.exe" NODE_SEA_BLOB "$out\tester.blob" --sentinel-fuse NODE_SEA_FUSE_fce680ab2cc467b6e072b8b5df1996b2 --overwrite
if ($LASTEXITCODE) { throw 'postject failed' }
"tester.exe  {0:N0} MB  sha256 {1}  (node {2}; the injection invalidates node's signature: the file is unsigned)" -f ((Get-Item "$out\tester.exe").Length / 1MB), (Get-FileHash "$out\tester.exe").Hash.ToLower(), (node --version)
Invoke-WebRequest "https://raw.githubusercontent.com/nodejs/node/$(node --version)/LICENSE" -OutFile "$out\Node-LICENSE.txt" -UseBasicParsing
if ($Dist) { Copy-Item "$out\tester.exe" $Dist -Force; "copied to $Dist" }
