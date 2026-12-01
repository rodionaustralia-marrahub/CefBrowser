# Read-only snapshot of the network and protection state, as JSON. Used by the live DPI test to
# prove that nothing is left changed: adapters, routes, DNS, proxy, hosts, drivers, protections.
$ErrorActionPreference = 'SilentlyContinue'
$adapters = Get-NetIPConfiguration | Where-Object { $_.NetAdapter.Status -eq 'Up' } | ForEach-Object {
  [ordered]@{ name = $_.InterfaceAlias; ipv4 = @($_.IPv4Address.IPAddress); gateway = @($_.IPv4DefaultGateway.NextHop)
              dns = @($_.DNSServer | Where-Object AddressFamily -eq 2 | ForEach-Object { $_.ServerAddresses } | Select-Object -Unique)
              mtu = (Get-NetIPInterface -InterfaceIndex $_.InterfaceIndex -AddressFamily IPv4).NlMtu }
}
$routes = Get-NetRoute -AddressFamily IPv4 | Where-Object DestinationPrefix -eq '0.0.0.0/0' | ForEach-Object { "$($_.InterfaceAlias) via $($_.NextHop) metric $($_.RouteMetric)" }
$inet = Get-ItemProperty 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Internet Settings'
$drivers = Get-CimInstance Win32_SystemDriver | Where-Object { $_.Name -match 'divert' } | ForEach-Object { [ordered]@{ name = $_.Name; state = $_.State; path = $_.PathName } }
$procs = Get-CimInstance Win32_Process | Where-Object { $_.Name -match '^(winws2?|rb_netsvc|goodbyedpi)\.exe$' } | ForEach-Object { [ordered]@{ name = $_.Name; pid = $_.ProcessId; parent = $_.ParentProcessId } }
$mp = Get-CimInstance -Namespace root/Microsoft/Windows/Defender -ClassName MSFT_MpComputerStatus
$dg = Get-CimInstance -Namespace root\Microsoft\Windows\DeviceGuard -ClassName Win32_DeviceGuard
[ordered]@{
  at = (Get-Date).ToString('o')
  adapters = @($adapters)
  defaultRoutes = @($routes)
  routeCount = @(Get-NetRoute -AddressFamily IPv4).Count
  winhttpProxy = ((netsh winhttp show proxy) -join ' ').Trim() -replace '\s+', ' '
  userProxy = [ordered]@{ enabled = $inet.ProxyEnable; server = "$($inet.ProxyServer)"; pac = "$($inet.AutoConfigURL)" }
  hostsSha256 = (Get-FileHash "$env:SystemRoot\System32\drivers\etc\hosts" -Algorithm SHA256).Hash.ToLower()
  firewall = @(Get-NetFirewallProfile | ForEach-Object { "$($_.Name)=$($_.Enabled)" })
  firewallRuleCount = @(Get-NetFirewallRule).Count
  divertDrivers = @($drivers)
  dpiProcesses = @($procs)
  protections = [ordered]@{
    uacEnableLUA = (Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System').EnableLUA
    antivirusProducts = @(Get-CimInstance -Namespace root/SecurityCenter2 -ClassName AntiVirusProduct | ForEach-Object { "$($_.displayName) state=$($_.productState)" })
    winDefendService = "$((Get-Service WinDefend).Status)"
    defenderRealtime = $mp.RealTimeProtectionEnabled; defenderAntivirus = $mp.AntivirusEnabled; defenderTamper = $mp.IsTamperProtected
    codeIntegrityEnforcement = $dg.CodeIntegrityPolicyEnforcementStatus; vbs = $dg.VirtualizationBasedSecurityStatus
    testSigning = [bool]((bcdedit /enum '{current}') -match 'testsigning\s+Yes')
    noIntegrityChecks = [bool]((bcdedit /enum '{current}') -match 'nointegritychecks\s+Yes')
  }
} | ConvertTo-Json -Depth 6 -Compress
