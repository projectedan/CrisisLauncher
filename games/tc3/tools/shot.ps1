# Runs the game, saves screenshots of its window at given times, then closes it normally (so the buffered log is
# kept in logs\<name>.out.log). Input comes from TC3_PAD_SCRIPT inside the game, never from the desktop: this script
# sends no keys and doesn't bring any window to the front.
#   powershell -NoProfile -File tools\shot.ps1 -Name intro -Pad "16:left;16.4:;17:cross;17.4:" -Shots "20,24,28" -EndAfter 30
param([string]$Name = "shot", [string]$Pad = "", [string]$Shots = "18", [int]$EndAfter = 0)
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class TcWin {
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
}
"@
$shotList = @($Shots.Split(",") | Where-Object { $_ -ne "" } | ForEach-Object { [double]$_ } | Sort-Object)
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root "out\game\ps2xRuntime\ps2EntryRunner.exe"
$disc = Join-Path $root "build\disc"
$env:TC3_PAD_SCRIPT = $Pad
$p = Start-Process -FilePath $exe -ArgumentList (Join-Path $disc "SLUS_206.45") -WorkingDirectory $disc `
    -RedirectStandardOutput (Join-Path $root "logs\$Name.out.log") -RedirectStandardError (Join-Path $root "logs\$Name.err.log") -PassThru
$start = Get-Date
foreach ($t in $shotList) {
    $wait = $t - ((Get-Date) - $start).TotalSeconds
    if ($wait -gt 0) { Start-Sleep -Milliseconds ([int]($wait * 1000)) }
    $p.Refresh(); $h = $p.MainWindowHandle
    if ($h -eq [IntPtr]::Zero) { "no window at $t s"; continue }
    $r = New-Object TcWin+RECT; [TcWin]::GetWindowRect($h, [ref]$r) | Out-Null
    $bmp = New-Object System.Drawing.Bitmap ($r.R - $r.L), ($r.B - $r.T)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $hdc = $g.GetHdc(); [TcWin]::PrintWindow($h, $hdc, 2) | Out-Null; $g.ReleaseHdc($hdc); $g.Dispose()
    $f = Join-Path $root ("logs\{0}_{1:00}.png" -f $Name, $t)
    $bmp.Save($f, [System.Drawing.Imaging.ImageFormat]::Png); $bmp.Dispose()
    "t=$t saved $f"
}
if ($EndAfter -gt 0) { $wait = $EndAfter - ((Get-Date) - $start).TotalSeconds; if ($wait -gt 0) { Start-Sleep -Seconds $wait } }
$null = $p.CloseMainWindow()
if (-not $p.WaitForExit(10000)) { Stop-Process -Id $p.Id -Force; "force-stopped" } else { "closed" }
