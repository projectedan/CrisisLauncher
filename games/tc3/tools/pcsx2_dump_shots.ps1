# Opens a .gs dump in PCSX2 (windowed), saves screenshots of its window every few seconds, then closes it normally.
# Sends no keys and changes no PCSX2 settings.
#   powershell -NoProfile -File tools\pcsx2_dump_shots.ps1 -Dump logs\gs_dumps\tc3_demo.gs -Seconds 60 -Every 4
param(
    [string]$Dump='logs\gs_dumps\tc3_demo.gs',
    [string]$Pcsx2="$env:USERPROFILE\Downloads\pcsx2-v2.8.1-windows-x64-Qt\pcsx2-qt.exe",
    [int]$Seconds=60, [int]$Every=4, [string]$Name='pcsx2'
)
$ErrorActionPreference='Stop'
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class PcWin {
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
}
"@
$root=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$dumpPath=[IO.Path]::GetFullPath((Join-Path $root $Dump))
$outDir=Join-Path $root 'logs\pcsx2_shots'
New-Item -ItemType Directory -Force $outDir | Out-Null
if(Get-Process pcsx2-qt -ErrorAction SilentlyContinue){throw 'PCSX2 is already running; close it first.'}
$p=Start-Process -FilePath $Pcsx2 -ArgumentList @('-batch','-nofullscreen','--',('"'+$dumpPath+'"')) -PassThru
$start=Get-Date
for($t=$Every;$t -le $Seconds -and -not $p.HasExited;$t+=$Every) {
    $wait=$t-((Get-Date)-$start).TotalSeconds
    if($wait -gt 0){Start-Sleep -Milliseconds ([int]($wait*1000))}
    $p.Refresh();$h=$p.MainWindowHandle
    if($null -eq $h -or $h -eq [IntPtr]::Zero){continue}
    $r=New-Object PcWin+RECT;[void][PcWin]::GetWindowRect($h,[ref]$r)
    $w=$r.R-$r.L;$hh=$r.B-$r.T;if($w -le 0 -or $hh -le 0){continue}
    $bmp=New-Object System.Drawing.Bitmap $w,$hh
    $g=[System.Drawing.Graphics]::FromImage($bmp);$dc=$g.GetHdc()
    [void][PcWin]::PrintWindow($h,$dc,2);$g.ReleaseHdc($dc);$g.Dispose()
    $bmp.Save((Join-Path $outDir ("{0}_{1:000}.png" -f $Name,$t)),[System.Drawing.Imaging.ImageFormat]::Png);$bmp.Dispose()
}
if(-not $p.HasExited){[void]$p.CloseMainWindow();if(-not $p.WaitForExit(15000)){Write-Output 'PCSX2 did not close by itself; left running.'}}
Get-ChildItem $outDir -Filter "$Name*.png" | Select-Object Length,Name
