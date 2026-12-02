# Display self-test (docs\DESIGN-display-clock.md, stage 0): the attract demo, in the foreground, once per
# configuration, with PresentMon recording when each picture really reaches the screen. It starts and closes the game
# itself; nothing has to be played. Leave the PC alone while it runs (about a minute and a half per configuration):
# a background window is shown by Windows in another way and measures nothing useful.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\display_selftest.ps1
#   ... -Only vulkan,d3d-plain     some of the configurations
#   ... -Seconds 90                longer runs
#   ... -Scene smoke               the draw work of saved smoke frames in place of the demo's (the picture is nonsense,
#                                  the load on the graphics card is not)
#   ... -Dry                       the author's check of the script itself: short runs in the background
#
# Results: logs\selftest\<time>\summary.txt (also printed), with each run's PresentMon file and game log beside it.
# It never stops a game it did not start, and refuses to begin while the game is running.
param(
    [int]$Seconds = 75,
    [string[]]$Only = @(),
    [ValidateSet('demo','smoke')][string]$Scene = 'demo',
    [switch]$Dry
)
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$pm = 'E:\Download\Porting\tools\downloads\presentmon\PresentMon-2.6.0-x64.exe'
if (-not (Test-Path -LiteralPath $pm)) { throw "PresentMon is not at $pm" }
if (Get-Process ps2EntryRunner -ErrorAction SilentlyContinue) { throw 'The game is running. Close it first.' }
$Only = @($Only | ForEach-Object { $_.Split(',') } | Where-Object { $_ -ne '' })

# The settings of tools\play_current.bat (no gun: the demo plays itself), then what each configuration adds.
$base = 'TC3_VU1_P31_NATIVE=1,TC3_MPEG_LAZY=1,TC3_MPEG_OPEN_GOP=1,TC3_MPEG_CLIP_GRID=1,TC3_MOVIE_AUDIO_NTSC=1,TC3_DL=1,TC3_DL_LIT=1,' +
        'TC3_GS_FLUSH_KB=256,TC3_IOP_QUANTUM=4096,TC3_VSYNC_LOCK=1,TC3_REC_PROFILE=0,TC3_BENCH_SKIP_DEMO=8'
$spu2 = 'E:\Download\Porting\tools\downloads\fukami\build-tc3-pcsx2-spu2'
if (Test-Path -LiteralPath (Join-Path $spu2 'tc3-pcsx2-spu2.dll')) { $base += ",TC3_SPU2_PCSX2=$spu2" }
# Saved smoke frames (run three's heaviest spot), replayed in place of every frame the demo sends.
if ($Scene -eq 'smoke') {
    $chains = @(Get-ChildItem (Join-Path $root 'logs\incidents') -Filter '20261115_233354_04_chain_*.bin' -ErrorAction SilentlyContinue | Sort-Object Name | ForEach-Object { $_.FullName })
    if (-not $chains.Count) { throw 'The saved smoke frames (logs\incidents\20261115_233354_04_chain_*.bin) are not there.' }
    $base += ',TC3_RECORDER=0,TC3_VIF1_CHAIN_REPLAY=' + ($chains -join '|')
}
$d3d = 'TC3_GS_CHILD_WINDOW=1,RRV_PCSX2_GS_PRESENT_PACING=0'
$configurations = @(
    @{ Name = 'vulkan';      Renderer = 'vulkan'; Extra = '';                              What = 'the normal launch: Vulkan into the game window, no display sync' },
    @{ Name = 'vulkan-send'; Renderer = 'vulkan'; Extra = 'TC3_GS_EARLY_SEND=1';           What = 'the same, with each frame sent to the graphics card as soon as it is drawn' },
    @{ Name = 'd3d';         Renderer = 'd3d11';  Extra = $d3d;                            What = 'Direct3D 11, own window, display sync, the renderer''s pacer off' },
    @{ Name = 'd3d-send';    Renderer = 'd3d11';  Extra = "$d3d,TC3_GS_EARLY_SEND=1";      What = 'the same, with each frame sent to the graphics card as soon as it is drawn' },
    @{ Name = 'd3d-paced';   Renderer = 'd3d11';  Extra = 'TC3_GS_CHILD_WINDOW=1';         What = 'Direct3D 11 with the renderer''s pacer on (not run unless asked for with -Only)'; Asked = $true }
)
if ($Only.Count) { $configurations = @($configurations | Where-Object { $Only -contains $_.Name }) }
else { $configurations = @($configurations | Where-Object { -not $_.Asked }) }
if (-not $configurations.Count) { throw 'No such configuration.' }
if ($Dry) { $Seconds = [Math]::Min($Seconds, 30) }

$stamp = Get-Date -Format 'yyyyMMdd_HHmmss'
$out = Join-Path $root "logs\selftest\$stamp"
New-Item -ItemType Directory -Force $out | Out-Null
$refresh = 60
try { $refresh = [int](Get-CimInstance Win32_VideoController | Where-Object { $_.CurrentRefreshRate -gt 0 } | Sort-Object CurrentRefreshRate -Descending | Select-Object -First 1).CurrentRefreshRate } catch {}
# The primary display's rate is what the game's window is on; the adapter list can name another display's.
try {
    Add-Type -AssemblyName System.Windows.Forms
    Add-Type @"
using System; using System.Runtime.InteropServices;
public static class TcMode {
  [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] public struct DEVMODE {
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string dmDeviceName; public short dmSpecVersion, dmDriverVersion, dmSize, dmDriverExtra; public int dmFields;
    public int dmPositionX, dmPositionY, dmDisplayOrientation, dmDisplayFixedOutput; public short dmColor, dmDuplex, dmYResolution, dmTTOption, dmCollate;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string dmFormName; public short dmLogPixels; public int dmBitsPerPel, dmPelsWidth, dmPelsHeight, dmDisplayFlags, dmDisplayFrequency;
    public int dmICMMethod, dmICMIntent, dmMediaType, dmDitherType, dmReserved1, dmReserved2, dmPanningWidth, dmPanningHeight; }
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern bool EnumDisplaySettingsW(string device, int mode, ref DEVMODE dm);
}
"@
    $dm = New-Object TcMode+DEVMODE; $dm.dmSize = [System.Runtime.InteropServices.Marshal]::SizeOf($dm)
    if ([TcMode]::EnumDisplaySettingsW([System.Windows.Forms.Screen]::PrimaryScreen.DeviceName, -1, [ref]$dm) -and $dm.dmDisplayFrequency -gt 1) { $refresh = $dm.dmDisplayFrequency }
} catch {}

$captures = @()
$notes = @("Display self-test ${stamp}: scene $Scene, $Seconds s per configuration, primary display $refresh Hz" + $(if ($Dry) { ' (DRY RUN IN THE BACKGROUND: figures mean nothing)' } else { '' }), '')
foreach ($c in $configurations) {
    if (Get-Process ps2EntryRunner -ErrorAction SilentlyContinue) { $notes += "$($c.Name): skipped, a game was running"; continue }
    Write-Host "== $($c.Name): $($c.What)"
    $csv = Join-Path $out "$($c.Name).csv"
    $recorder = Start-Process -FilePath $pm -ArgumentList '--process_name','ps2EntryRunner.exe','--output_file',$csv,'--date_time','--no_console_stats','--session_name','TC3SelfTest','--stop_existing_session' -WindowStyle Hidden -PassThru
    $set = $base; if ($c.Extra) { $set += ',' + $c.Extra }
    $arguments = @('-NoProfile','-ExecutionPolicy','Bypass','-File',(Join-Path $PSScriptRoot 'run_pcsx2_gs.ps1'),'-Name',"selftest_$($c.Name)",'-Bench','-Fast','-Scale','4','-Window','1440x1080',
                   '-Renderer',$c.Renderer,'-Seconds',"$Seconds",'-Set',$set)
    if ($Dry) { $arguments += '-Background' }
    try { & powershell @arguments 2>$null | Out-Null } catch { $notes += "$($c.Name): the launcher failed: $_" }
    # Through cmd: PresentMon prints a warning on stderr here, which PowerShell 5 would turn into a failure.
    cmd /d /c "`"$pm`" --session_name TC3SelfTest --terminate_existing_session >nul 2>&1"
    if (-not $recorder.WaitForExit(8000)) { $recorder.Kill(); $notes += "$($c.Name): the recorder had to be ended (its file may be short)" }
    $log = Join-Path $root "logs\selftest_$($c.Name).err.log"
    if (Test-Path -LiteralPath $log) {
        Copy-Item -LiteralPath $log -Destination (Join-Path $out "$($c.Name).err.log")
        $lines = Select-String -LiteralPath $log -Pattern 'tc3:crash|renderer: PCSX2|presentation vsync|early send|display lock: ' | ForEach-Object { '    ' + $_.Line.Substring(0, [Math]::Min(330, $_.Line.Length)) }
        $notes += "$($c.Name): $($c.What)"; $notes += $lines; $notes += ''
    }
    if (Test-Path -LiteralPath $csv) { $captures += "$($c.Name)=$csv" }
    Start-Sleep -Seconds 2
}
$summary = Join-Path $out 'summary.txt'
$table = if ($captures.Count) { & python -I (Join-Path $PSScriptRoot 'selftest_summary.py') 25 $refresh @captures 2>&1 } else { 'no recordings' }
($notes + $table) | Out-File -Encoding utf8 -LiteralPath $summary
Get-Content -LiteralPath $summary
Write-Host "`nSaved: $summary"
