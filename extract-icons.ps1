# list:    icons.ps1 -Dll x.dll -NamesOut names.txt
# extract: icons.ps1 -Dll x.dll -Map map.txt -OutDir dir     (map lines: "<button id> <RESOURCE_NAME>")
#          -Prefer picks the size: largest first by default (phone); '_40','_32','_64','' for the ESP32 screen.
param([string]$Dll, [string]$NamesOut, [string]$Map, [string]$OutDir, [string[]]$Prefer = @('_128', '_96', '_64', '_40', ''))
Add-Type -TypeDefinition @"
using System; using System.Collections.Generic; using System.Runtime.InteropServices;
public static class Ico {
  [DllImport("kernel32", SetLastError=true, CharSet=CharSet.Unicode)] static extern IntPtr LoadLibraryEx(string f, IntPtr h, uint fl);
  delegate bool NameProc(IntPtr m, IntPtr t, IntPtr n, IntPtr p);
  [DllImport("kernel32", CharSet=CharSet.Unicode)] static extern bool EnumResourceNames(IntPtr m, string t, NameProc cb, IntPtr p);
  [DllImport("kernel32", CharSet=CharSet.Unicode)] static extern IntPtr FindResource(IntPtr m, string n, string t);
  [DllImport("kernel32")] static extern IntPtr LoadResource(IntPtr m, IntPtr r);
  [DllImport("kernel32")] static extern IntPtr LockResource(IntPtr h);
  [DllImport("kernel32")] static extern uint SizeofResource(IntPtr m, IntPtr r);
  static IntPtr mod;
  public static void Open(string dll) { mod = LoadLibraryEx(dll, IntPtr.Zero, 0x22); }
  public static List<string> Names() {
    var l = new List<string>();
    EnumResourceNames(mod, "PNG", (m, t, n, p) => { if ((n.ToInt64() >> 16) != 0) l.Add(Marshal.PtrToStringUni(n)); return true; }, IntPtr.Zero);
    return l;
  }
  public static byte[] Get(string name) {
    var r = FindResource(mod, name, "PNG"); if (r == IntPtr.Zero) return null;
    var size = SizeofResource(mod, r); var p = LockResource(LoadResource(mod, r));
    var b = new byte[size]; Marshal.Copy(p, b, 0, (int)size); return b;
  }
}
"@
[Ico]::Open($Dll)
if ($NamesOut) { [Ico]::Names() | Sort-Object | Set-Content $NamesOut; "names: " + (Get-Content $NamesOut).Count }
if ($Map) {
  New-Item -ItemType Directory -Force $OutDir | Out-Null
  foreach ($line in Get-Content $Map) {
    if ($line -match '^\s*(\S+)\s+(\S+)') {
      $b = $null
      foreach ($sfx in $Prefer) { if (-not $b) { $b = [Ico]::Get($matches[2] + $sfx) } }
      if ($b) { [IO.File]::WriteAllBytes((Join-Path $OutDir "$($matches[1]).png"), $b) } else { "MISSING $($matches[1]) $($matches[2])" }
    }
  }
}
