# Prints integrity level + CEF process type for every process with the given image name.
# Used by tests to prove the browser is not running with the admin (High) token.
param([Parameter(Mandatory)][string]$Name)

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class ProcIL {
  [DllImport("kernel32.dll", SetLastError=true)] static extern IntPtr OpenProcess(uint a, bool b, int pid);
  [DllImport("advapi32.dll", SetLastError=true)] static extern bool OpenProcessToken(IntPtr h, uint a, out IntPtr t);
  [DllImport("advapi32.dll", SetLastError=true)] static extern bool GetTokenInformation(IntPtr t, int cls, IntPtr buf, int len, out int ret);
  [DllImport("advapi32.dll")] static extern IntPtr GetSidSubAuthority(IntPtr sid, int n);
  [DllImport("advapi32.dll")] static extern IntPtr GetSidSubAuthorityCount(IntPtr sid);
  [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
  // Returns the integrity RID (0x1000 low, 0x2000 medium, 0x3000 high, 0 untrusted) or -1.
  public static int Get(int pid) {
    IntPtr h = OpenProcess(0x1000, false, pid); if (h == IntPtr.Zero) return -1;
    IntPtr t; if (!OpenProcessToken(h, 8, out t)) { CloseHandle(h); return -1; }
    int len; GetTokenInformation(t, 25, IntPtr.Zero, 0, out len);
    IntPtr buf = Marshal.AllocHGlobal(len); int rid = -1;
    if (GetTokenInformation(t, 25, buf, len, out len)) {
      IntPtr sid = Marshal.ReadIntPtr(buf);
      int n = Marshal.ReadByte(GetSidSubAuthorityCount(sid));
      rid = Marshal.ReadInt32(GetSidSubAuthority(sid, n - 1));
    }
    Marshal.FreeHGlobal(buf); CloseHandle(t); CloseHandle(h); return rid;
  }
}
'@

Get-CimInstance Win32_Process -Filter "Name='$Name'" | ForEach-Object {
  $type = if ($_.CommandLine -match '--type=([\w-]+)') { $Matches[1] } else { 'browser' }
  $sub = if ($_.CommandLine -match '--utility-sub-type=([\w.]+)') { $Matches[1] } else { '' }
  $rid = [ProcIL]::Get($_.ProcessId)
  $il = switch ($rid) { 0 {'Untrusted'} 0x1000 {'Low'} 0x2000 {'Medium'} 0x3000 {'High'} 0x4000 {'System'} default { "rid=$rid" } }
  [pscustomobject]@{ Pid=$_.ProcessId; Type=$type; Sub=$sub; Integrity=$il; WorkingSetMB=[math]::Round($_.WorkingSetSize/1MB); PrivateMB=[math]::Round($_.PrivatePageCount/1MB) }
}
