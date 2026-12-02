# Trial: the development build (out\game) with PCSX2's GS renderer through the bridge DLL.
#   powershell -NoProfile -File tools\run_pcsx2_gs.ps1                      normal play, real input
#   powershell -NoProfile -File tools\run_pcsx2_gs.ps1 -Bench -Seconds 70   benchmark input, closes itself
#   ... -Session   a profiling session (play_current.bat profile): logs\sessions\<date_time>\, waits for the game to close
# Uses the reference profile's CPU-side settings; our own Vulkan renderer is off.
param(
    [ValidatePattern('^[A-Za-z0-9_-]+$')][string]$Name='pcsx2_gs',
    [ValidateSet('d3d11','vulkan','software')][string]$Renderer='d3d11',
    [string]$Bridge='E:\Download\Porting\tools\downloads\fukami\build-pcsx2-gs-bridge\pcsx2-gs-bridge',
    [switch]$Bench,
    [switch]$Fast,
    [int]$Seconds=0,
    [int]$DumpVSyncs=0,
    [ValidateRange(0,8)][int]$Scale=0,          # 0 = field mode at native size; 1..8 = full-frame mode at that scale
    [ValidatePattern('^(\d+x\d+)?$')][string]$Window='',
    [string[]]$Set=@(),                         # extra NAME=value environment overrides
    [string]$Shots='',
    [string]$Burst='',                          # 'second,count,x,y,w,h' (tools\burst_scroll.py reads the result)
    [string]$VifBench='',                       # folder of recorded frames: run the drawing test bench on it and print its table (no game, no window)
    [switch]$Session,                           # profiling session (see the block below)
    [switch]$Background,                        # test runs while the PC is in use: the window opens behind the others and focus goes back
    [string]$Exe='',                            # another runtime build (default out\game; the split one: out\game_split\ps2xRuntime\ps2EntryRunner.exe)
    [string]$Elf='',                            # another extracted disc's SLUS_209.27 (default build\disc; a player kit's: <kit>\build\disc)
    [string]$Recipe=''                          # write the launch recipe to this file and start nothing (tools\make_kit.ps1: the kit's config\launch.txt)
)
$ErrorActionPreference='Stop'
$root=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$profile=Get-Content -LiteralPath (Join-Path $PSScriptRoot 'reference_profile.json') -Raw | ConvertFrom-Json
$exe=if($Exe){[IO.Path]::GetFullPath($Exe)}else{Join-Path $root 'out\game\ps2xRuntime\ps2EntryRunner.exe'}
$elf=if($Elf){[IO.Path]::GetFullPath($Elf)}else{Join-Path $root 'build\disc\SLUS_209.27'}
if(-not(Test-Path -LiteralPath (Join-Path $Bridge 'rrv-pcsx2-gs-bridge.dll'))){throw "Bridge DLL missing in $Bridge (tools\build_pcsx2_bridge.bat)."}
if(Get-Process ps2EntryRunner -ErrorAction SilentlyContinue){throw 'The game is already running.'}
Get-ChildItem Env: | Where-Object {$_.Name -match '^(TC3_|HCTP_|VENDETTA_|WOTM_|PS2X_|RRV_)'} | ForEach-Object {Remove-Item -LiteralPath "Env:$($_.Name)"}
foreach($property in $profile.environment.PSObject.Properties) {
    if($property.Name -match '^TC3_GS_|^VK_'){continue}   # our own renderer's switches stay off
    [Environment]::SetEnvironmentVariable($property.Name,[string]$property.Value,'Process')
}
$env:TC3_GS_PCSX2=$Bridge
$env:TC3_GS_PCSX2_RENDERER=$Renderer
$env:VK_LOADER_LAYERS_DISABLE='~implicit~'   # as the reference profile: no overlay layers inside the Vulkan loader
$env:RRV_PCSX2_GS_CPU_SPRITE_BW='0'     # the bridge's default is a Ridge Racer V setting
# Blending accuracy High (3), the user's call 2026-11-29, in all three games. PCSX2's default and the bridge's until
# then was Basic (1). Measured muted: Crisis Zone's outdoor attract scenes change (a bright sky for a flat grey one;
# the user: the bright one is right); Time Crisis 3's demos show no visible change; Time Crisis II's 3D not compared.
# Renderer time about the same; blended draws use other pipelines, so each scene builds them once (the list grows
# in play). -Set "RRV_PCSX2_GS_BLEND=1" (launcher word blend1) = Basic again.
$env:RRV_PCSX2_GS_BLEND='3'
# Also a Ridge Racer V default (PCSX2's "texture inside render target"). Time Crisis 3 makes its haze (night sniper
# stage, the scope view) by reading the depth buffer at 0x8C as 8-bit tiles; with the option on, every other field
# (the one drawn into the buffer at 0x46, just below the depth buffer) took those tiles from the colour buffer and
# the haze covered the whole picture: an intense flicker. PCSX2's own default is off.
# Crisis Zone, 2026-11-26: 2 (merge targets), PCSX2's GameIndex value for this game ("fixes Grassmarket district boss
# model", PCSX2 issue 10768). That issue's GS dump replayed through this GS: 0 drew rainbow blocks over the see-through
# boss, 2 matched the software renderer. The menus and Technology Center area 1 looked the same either way.
# -Set "RRV_PCSX2_GS_METAL_TEXTURE_INSIDE_RT=0" (launcher word rt0) puts the old value back for a comparison.
$env:RRV_PCSX2_GS_METAL_TEXTURE_INSIDE_RT='2'
# Display sync, 2026-11-15. The bridge's Vulkan swap chain was VK_PRESENT_MODE_IMMEDIATE: fine in a window, where the
# compositor shows whole frames, but in the borderless mode (Quick Menu, DISPLAY) Windows flips the game's frames
# straight to the screen and they tear (user, area 2 run). Mailbox: the newest whole frame at each refresh, and the
# renderer never waits for the display. Measured in a window against immediate and FIFO: the same field rate,
# renderer time and game frame times. -Set "RRV_PCSX2_GS_VSYNC=0" puts it back.
$env:RRV_PCSX2_GS_VSYNC='1'
$env:RRV_PCSX2_GS_DISPLAY_SYNC='mailbox'
# Texture preloading. Was 0 (none), PCSX2's game database entry for Time Crisis 3 (SLUS-20645), copied with this file.
# Crisis Zone has no such entry, so PCSX2 runs it at its default 2 (whole textures). With 0, the Garland Technology
# Center boss's torso plate showed rectangular patches of his belt and headband textures, growing over the fight
# (2026-11-26: fixed with 2 in the user's play run; preload alone, palettes still on the GPU, so no new shaders).
# Scripted runs: the same renderer time. -Set "TC3_PCSX2_GS_PRELOAD=0" (launcher word preload0) for a comparison.
$env:TC3_PCSX2_GS_PRELOAD='2'
$env:TC3_PCSX2_GS_LOG=Join-Path $root "logs\$Name.pcsx2.log"
# 2026-11-26: PCSX2's data folder is this game's own (its shader and pipeline caches in cache\pcsx2\cache), not
# Documents\PCSX2, which an installed PCSX2 shares. The pipeline list: every GPU pipeline this game has used, built as
# the renderer starts so none is built for the first time in play; each run adds the new ones (tc3_gs_pcsx2.cpp,
# precompilePipelines). -Set "TC3_PCSX2_GS_PIPELINES=off" turns it off (unset, the game finds this tree's list itself);
# another TC3_PCSX2_GS_DATA_DIR = another cache.
$env:TC3_PCSX2_GS_DATA_DIR=Join-Path $root 'cache\pcsx2'
$env:TC3_PCSX2_GS_PIPELINES=Join-Path $root 'config\pcsx2_pipelines.bin'
if($Window){$env:TC3_WINDOW=$Window}
if($Scale -gt 0) {
    # Full-frame mode: each 640x224 field is drawn as a progressive frame at <Scale>x. Ridge Racer V extras off;
    # half-pixel offset 5 is PCSX2's own fix for this game when upscaling.
    $env:TC3_GS_PCSX2_MODE='full'
    $env:RRV_PCSX2_GS_FULL_SCALE="$Scale"
    $env:RRV_PCSX2_GS_FULL_HPO='5'
    $env:RRV_PCSX2_GS_FULL_ROUND_SPRITE='0'
    $env:RRV_PCSX2_GS_FULL_DOF_NATIVE='0'
    $env:RRV_PCSX2_GS_FULL_LARGE_ST='0'
    $env:RRV_PCSX2_GS_SPRITE_FILTER='ps2'
}
if($Fast) {   # the verified speed options, all still opt-in (HANDOVER "Step 5")
    $env:TC3_VIF1_ASYNC='1';$env:TC3_VU1_THROUGHPUT='2';$env:TC3_VU1_XGKICK_IMMEDIATE='1';$env:TC3_CLOCK_NO_CATCHUP='1'
    $env:TC3_PRECISE_WAIT='1'
    $env:TC3_PRECISE_PACING='1'    # 2026-11-20 (from Time Crisis 3): the pacing wait sleeps on the high-resolution timer and spins, as the frame-deadline wait; attract demo menus and movies: late frames 55-79 -> 0, frames more than 1 ms off 584-691 -> 0
    $env:TC3_VIF1_READ_NOSYNC='1'   # 2026-11-13: GS stream identical, long frames 59 -> 40 on the full route
    $env:TC3_VU1_DIRECT='1';$env:TC3_VU0_LIGHT_RESET='1'   # 2026-11-13: GS stream identical over 4,329 frames
    $env:TC3_VU1_P31_PAIRS='1'      # 2026-11-13: verified 921,600 programs, 0 differed (needs TC3_VU1_P31_NATIVE=1)
    $env:TC3_VU0_LEAN='1'           # 2026-11-13: TC3_VU0_LEAN_VERIFY=1 compared 17.8 million calls, 0 differed
    $env:TC3_VU0_DIRECT='1'         # 2026-11-14: TC3_VU0_DIRECT=2 compared the whole context on 15.7 million calls, 0 differed
    $env:TC3_VU0_DIRECT_ALL='1'     # 2026-11-20 (from Time Crisis 3): the other VU0 programs direct too; TC3_VU0_DIRECT=2 compared 20.4 million calls over the 200 s attract demo, 0 differed; this game seldom calls them, so no measurable gain here
    $env:TC3_EARLY_KICK='1'        # 2026-11-14: one frame less from pad to picture (menu 66 -> 50 ms); gameplay sections of the attract loop 0.2-1.2% of fields over 1 ms off against 0%
    $env:TC3_IOP_PRERUN='1'        # 2026-11-14: with the music player working, ticks over 0.25 ms off went 82% -> 0.3%
    # [tc2] 2026-11-18: the IOP scheduler's one-pass scan and its cache of "no thread ready" (Time Crisis 3's, never
    # set here). TC3_IOP_VERIFY=1 over 200 s of the attract demo (movie and play): 14.7 million scans and 262 million
    # cached decisions, all the same as the full scheduler's. It is asked about 1.4 million times a second.
    $env:TC3_IOP_SINGLE_SCAN='1';$env:TC3_IOP_IDLE_CACHE='1'
    # '2' (2026-11-17, later): the whole batch natively, last pass, XGKICK and program end included. TC3_VU1_P30_VERIFY=1 on
    # the bench's 265 frames: every batch against the generated code, 0 differed; bench play total 977 -> 934 ms. '1' = as before:
    $env:TC3_VU1_P30_NATIVE='2'    # [tc2] 2026-11-17: src/game/tc2_vu1_p30.cpp; TC3_VU1_P30_VERIFY=1 compared 8.4 million batches of the attract demo (registers, memory, cycles, packets), 0 differed; replayed outdoor chains 16.7-17.8 -> 15.8 ms
    $env:TC3_VU1_KEEP_FLAGS='1'    # [tc2] 2026-11-17: programs with one MAC flag test run compiled (vu1_recomp.py flag_plan); bench logs\corpus\demo: 118 frames, packets and end state as the interpreter's, worst frame 27.5 -> 13.5 ms
    # [tc2] 2026-11-18: the movie switches play_current.bat uses ($MOVIE there). Without them each second of the
    # intro movie (33 pictures) was decoded at once on the game's thread: one late frame a second, the picture
    # hopping (seen by the user in test runs; their play log has none of it). -Set "TC3_MPEG_LAZY=0" for the old way.
    $env:TC3_MPEG_LAZY='1';$env:TC3_MPEG_OPEN_GOP='1';$env:TC3_MPEG_CLIP_GRID='1';$env:TC3_MOVIE_AUDIO_NTSC='1'
    # [tc2] 2026-11-18: Time Crisis 3's cache of decoded IPU pictures, ON. The main menu decodes about 1,900 small
    # pictures a second and the demo's boat stage about 1,560 (in memory only, never written to disk). Switched off
    # on 2026-11-16 as a suspect for scrambled menu pictures, which were the runtime's sceIpuInit loading the wrong
    # tables (fixed that day). Check mode (=2, decode everything and compare each repeat with the kept copy): main
    # menu 95,256 and demo stages 46,771 repeats, 0 differed. On: 0 fallbacks; game thread on the main menu 23.6% ->
    # 17.9%, boat stage 30.2% -> 25.3%. -Set "TC3_IPU_MEMO=0" = off, =2 = check.
    $env:TC3_IPU_MEMO='1'
}
# "-File" passes 'A=1','B=2' as one string, so split on commas as well.
# A value that needs a comma of its own writes it as '|' (TC3_WATCH=addr|size, RRV_PCSX2_GS_DRAWDUMP_FRAMES=2040|1).
# 2026-11-21: test runs keep their own Quick Menu settings (windowed, the launcher's resolution), not the player's
# tc3_settings.ini: with the player's borderless 1440p the test window behind others ran at 24 FPS. -Set overrides it.
$testSettings=Join-Path $root 'logs\test_settings.ini'
# [cz] 2026-11-21: disc reads take a PS2 drive's time on the IOP's clock (iop_cdvd.cpp). Crisis Zone only (the user:
# no need in Time Crisis II and 3): instant reads made the stage loads finish early, and the sound driver, which stops
# the stage-name announcer when they do, cut its last 41 ms. -Set "TC3_CD_TIMING=0" = instant reads.
$env:TC3_CD_TIMING='1'
# [cz] 2026-11-23: drawing chains queued instead of the game waiting for each (tc3_vif1_worker.cpp), together with
# cz_overrides.cpp's store-image entries that no longer spin on GS FINISH: the frames with several chains (tank boss,
# cutscenes, behind the shield) stop waiting out the whole drawing. -Set "TC3_VIF1_QUEUE=0,CZ_STORE_IMAGE=0" = as before.
$env:TC3_VIF1_QUEUE='1'
if($Background){   # only test runs: the play launcher keeps the player's own file (fixed 2026-11-21: plays used this one)
if(-not (Test-Path -LiteralPath $testSettings)){Set-Content -LiteralPath $testSettings -Value "window_mode = 0" -Encoding ascii}
$env:TC3_SETTINGS_FILE=$testSettings
}
foreach($pair in ($Set | ForEach-Object {$_.Split(',')} | Where-Object {$_ -ne ''})){$n,$v=$pair.Split('=',2);[Environment]::SetEnvironmentVariable($n,$v.Replace('|',','),'Process')}
if($Bench){$env:TC3_BENCH_DEMO='1'}
if($Recipe) {
    # The launch recipe (2026-11-30, for the Crisis Launcher): everything this script would set for the run, written
    # down so a launcher can start the game without PowerShell or this tree: the exe, the game's executable and each
    # environment variable, with this tree's folder as {root} (a kit keeps the tree's layout; the bridges are in
    # {root}\bridge there). One source for the settings: play and the kit cannot drift apart.
    $lines=New-Object System.Collections.Generic.List[string]
    $lines.Add('exe=game\ps2EntryRunner.exe')
    $lines.Add('elf=build\disc\'+(Split-Path $elf -Leaf))
    Get-ChildItem Env: | Where-Object {$_.Name -match '^(TC3_|TC2_|CZ_|RRV_|VK_|PS2X_)'} | Sort-Object Name | ForEach-Object {
        $v=[string]$_.Value
        if($_.Name -eq 'TC3_GS_PCSX2'){$v='{root}\bridge\gs'}
        elseif($_.Name -eq 'TC3_SPU2_PCSX2'){$v='{root}\bridge\spu2'}
        else{$v=$v.Replace($root,'{root}')}
        if($v -match '[A-Za-z]:\\'){throw "recipe: $($_.Name) holds a path outside this tree: $v"}
        $lines.Add("env $($_.Name)=$v")
    }
    [IO.File]::WriteAllLines($Recipe,$lines)
    Write-Output "recipe: $($lines.Count) lines in $Recipe"
    return
}
if($Session) {   # profiling session (2026-11-20): everything for a later look, in logs\sessions\<date_time>\ (tools\session_report.py)
    $sessionStamp=Get-Date -Format 'yyyyMMdd_HHmmss'
    $sessionDir=Join-Path $root "logs\sessions\$sessionStamp"
    New-Item -ItemType Directory -Force (Join-Path $sessionDir 'shots') | Out-Null
    $env:TC3_VIF1_TRACE=Join-Path $sessionDir 'frames.txt'          # every frame, written by a thread of its own
    $env:TC3_GS_FIELD_TRACE=Join-Path $sessionDir 'fields.txt'      # every field the renderer finishes
    $env:TC3_RECORDER_DIR="..\..\logs\sessions\$sessionStamp\incidents"   # the flight recorder's incidents (relative to the game's folder)
    $env:TC3_RECORDER_MAX='120'
    $env:TC3_VU0_MISS='1'                                             # VU0 programs still interpreted: counted, their code saved
    $env:TC3_PROFILE_SESSION=Join-Path $sessionDir 'game_thread.txt' # the game thread sampled ~200 times a second (tools\profile_session.py; from Time Crisis 3, 2026-11-29)
    # [cz] 2026-11-26 (pan stutter): the game's own camera every frame (tools: E:\Download\Porting\tools\cam_steps.py),
    # written by the async log writer like the traces above, so a stutter it shows is the game's, not the trace's.
    $env:TC3_CAMERA_TRACE=Join-Path $sessionDir 'camera_trace.bin'
    Copy-Item -LiteralPath ($exe -replace '\.exe$','.map') -Destination $sessionDir -ErrorAction SilentlyContinue   # names for the profiles
}
if($DumpVSyncs -gt 0) {   # also record what the bridge is fed, as a PCSX2 dump, for a comparison in stock PCSX2
    New-Item -ItemType Directory -Force (Join-Path $root 'logs\gs_dumps') | Out-Null
    $env:TC3_GS_DUMP=Join-Path $root "logs\gs_dumps\$Name.gs";$env:TC3_GS_DUMP_VSYNCS="$DumpVSyncs"
}
$outLog=Join-Path $root "logs\$Name.out.log"
$errLog=Join-Path $root "logs\$Name.err.log"
if($Session){$outLog=Join-Path $sessionDir 'game.out.log';$errLog=Join-Path $sessionDir 'game.err.log'}
# Keep the run before this one (the user played twice and the first session's log was gone, 2026-11-16).
foreach($log in $outLog,$errLog){if(Test-Path -LiteralPath $log){Move-Item -LiteralPath $log -Destination ($log -replace '\.log$','.prev.log') -Force}}
if($VifBench) {   # the drawing test bench (src\game\tc2_vif1_bench.cpp): the program runs the frames and ends by itself
    $env:TC3_VIF1_BENCH=[IO.Path]::GetFullPath((Join-Path $root $VifBench))
    $process=Start-Process -FilePath $exe -ArgumentList ('"'+$elf+'"') -WorkingDirectory (Split-Path $elf) -RedirectStandardOutput $outLog -RedirectStandardError $errLog -WindowStyle Hidden -PassThru -Wait
    Get-Content -LiteralPath $outLog
    return
}
if($Background) {
    Add-Type @"
using System; using System.Runtime.InteropServices;
public static class TcFocus {
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int cx, int cy, uint flags);
}
"@
    $front=[TcFocus]::GetForegroundWindow()
}
$sessionStart=Get-Date;$sessionStartMs=[DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds()
$process=Start-Process -FilePath $exe -ArgumentList ('"'+$elf+'"') -WorkingDirectory (Split-Path $elf) -RedirectStandardOutput $outLog -RedirectStandardError $errLog -WindowStyle Normal -PassThru
Write-Output "PID $($process.Id); logs: $outLog, $errLog"
# [cz] 2026-11-26 (pan stutter): a session also records what reached the screen, with PresentMon (when to the
# picture changed: E:\Download\Porting\tools\presentmon_seconds.py), from its own process, hidden; stopped by the
# session's end below. Needs the Performance Log Users group (this account has it) or an elevated window. Its display
# columns mean something only while the game window is visible (a test window behind others: most frames "never shown").
# 2026-11-26, after the user's first run lost its capture: a PresentMon killed outright leaves its trace session
# running (`logman query -ets`), and the next one with that name then failed without a word. So each session has a
# trace of its own name, leftovers of ours are stopped first, PresentMon is stopped through its trace (it then ends by
# itself and closes the file), and its messages go to presentmon.log.
$presentMon='E:\Download\Porting\tools\downloads\presentmon\PresentMon-2.6.0-x64.exe'
$presentMonProcess=$null
$presentMonTrace=$null
if($Session -and (Test-Path -LiteralPath $presentMon)) {
    foreach($old in (& logman query -ets 2>$null | Select-String -Pattern '^(Cz\w+)\s+Trace' | ForEach-Object { $_.Matches[0].Groups[1].Value })) { & logman stop $old -ets 2>&1 | Out-Null }
    $presentMonTrace="CzSession_$sessionStamp"
    $pmArgs=@('--process_name',(Split-Path $exe -Leaf),'--date_time','--output_file',('"'+(Join-Path $sessionDir 'presentmon.csv')+'"'),
              '--no_console_stats','--session_name',$presentMonTrace,'--stop_existing_session')
    $presentMonProcess=Start-Process -FilePath $presentMon -ArgumentList $pmArgs -WindowStyle Hidden -PassThru `
        -RedirectStandardOutput (Join-Path $sessionDir 'presentmon.log') -RedirectStandardError (Join-Path $sessionDir 'presentmon.err.log')
}
if($Background) {
    # The game window (not the console) appears a moment after the start: send it behind and give the focus back.
    for($i=0;$i -lt 100 -and -not $process.HasExited;$i++) {
        Start-Sleep -Milliseconds 100;$process.Refresh();$h=$process.MainWindowHandle
        if($h -ne [IntPtr]::Zero) {
            [void][TcFocus]::SetWindowPos($h,[IntPtr]1,0,0,0,0,0x13)   # HWND_BOTTOM; no size, no move, no activate
            if($front -ne [IntPtr]::Zero -and [TcFocus]::GetForegroundWindow() -eq $h){[void][TcFocus]::SetForegroundWindow($front)}
            if($i -gt 30){break}   # the console comes first; keep going for 3 s so the game window is caught too
        }
    }
}
if($Session) {
    # The session: a small picture of the game window every 10 s (PrintWindow: the window's own content, never the
    # screen; it makes Windows draw the window once more, which can delay a field now and then: the report marks late
    # frames just after a picture), until the game closes (or -Seconds), then the saved VU0 code, the Quick Menu
    # settings and session.txt.
    Add-Type -AssemblyName System.Drawing
    Add-Type @"
using System; using System.Runtime.InteropServices;
public static class TcSession {
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
}
"@
    [void][TcSession]::SetProcessDPIAware()
    $jpeg=[System.Drawing.Imaging.ImageCodecInfo]::GetImageEncoders() | Where-Object {$_.MimeType -eq 'image/jpeg'}
    $quality=New-Object System.Drawing.Imaging.EncoderParameters 1
    $quality.Param[0]=New-Object System.Drawing.Imaging.EncoderParameter ([System.Drawing.Imaging.Encoder]::Quality),([long]70)
    $info=New-Object System.Collections.Generic.List[string]
    $info.Add("game: Time Crisis: Crisis Zone")
    $info.Add("started: $($sessionStart.ToString('yyyy-MM-dd HH:mm:ss')) (unix ms $sessionStartMs; shots\<seconds>.jpg count from here)")
    $exeItem=Get-Item -LiteralPath $exe
    $info.Add("exe: built $($exeItem.LastWriteTime.ToString('yyyy-MM-dd HH:mm:ss')), $($exeItem.Length) bytes")
    $git=& { $ErrorActionPreference='Continue'; try { (git -C $root rev-parse --short HEAD 2>$null) } catch { '' } }
    $dirty=& { $ErrorActionPreference='Continue'; try { @(git -C $root status --porcelain --untracked-files=no 2>$null).Count } catch { 0 } }
    if($git){$info.Add("git: $git, $dirty tracked files changed")}
    try {
        $cpu=(Get-CimInstance Win32_Processor | Select-Object -First 1).Name.Trim()
        $ram=[math]::Round((Get-CimInstance Win32_ComputerSystem).TotalPhysicalMemory/1GB)
        $gpu=(Get-CimInstance Win32_VideoController | ForEach-Object {$_.Name}) -join ', '
        $info.Add("machine: $cpu, $([Environment]::ProcessorCount) logical processors, $ram GB; $gpu")
    } catch {}
    # 2026-11-26: the pipeline list's size at the start and the end (the session adds what it meets for the first time)
    $pipelineList=$env:TC3_PCSX2_GS_PIPELINES
    $pipelineCount={ if($pipelineList -and (Test-Path -LiteralPath $pipelineList)){[int][math]::Max(0,((Get-Item -LiteralPath $pipelineList).Length-32)/40)}else{0} }
    if($pipelineList){$info.Add("pipeline list: $(& $pipelineCount) entries at the start ($pipelineList)")}
    $info.Add('environment:')
    Get-ChildItem Env: | Where-Object {$_.Name -match '^(TC3_|TC2_|RRV_|VK_)'} | Sort-Object Name | ForEach-Object {$info.Add("  $($_.Name)=$($_.Value)")}
    [IO.File]::WriteAllLines((Join-Path $sessionDir 'session.txt'),$info)
    $clock=[Diagnostics.Stopwatch]::StartNew();$next=10;$pictures=0
    while(-not $process.HasExited) {
        if($Seconds -gt 0 -and $clock.Elapsed.TotalSeconds -ge $Seconds){break}
        Start-Sleep -Milliseconds 200
        $at=((Get-Date)-$sessionStart).TotalSeconds
        if($at -lt $next){continue}
        $next=[math]::Floor($at/10)*10+10
        try {
            $process.Refresh();$h=$process.MainWindowHandle
            if($null -eq $h -or $h -eq [IntPtr]::Zero){continue}
            $r=New-Object TcSession+RECT;[void][TcSession]::GetWindowRect($h,[ref]$r)
            $w=$r.R-$r.L;$hh=$r.B-$r.T;if($w -le 0 -or $hh -le 0){continue}
            $bmp=New-Object System.Drawing.Bitmap $w,$hh
            $g=[System.Drawing.Graphics]::FromImage($bmp);$dc=$g.GetHdc();[void][TcSession]::PrintWindow($h,$dc,2);$g.ReleaseHdc($dc);$g.Dispose()
            $tw=480;$th=[int][math]::Max(1,$hh*$tw/$w)
            $small=New-Object System.Drawing.Bitmap $tw,$th
            $sg=[System.Drawing.Graphics]::FromImage($small);$sg.InterpolationMode=[System.Drawing.Drawing2D.InterpolationMode]::HighQualityBilinear
            $sg.DrawImage($bmp,0,0,$tw,$th);$sg.Dispose();$bmp.Dispose()
            $small.Save((Join-Path $sessionDir ("shots\{0:00000}.jpg" -f [int]$at)),$jpeg,$quality);$small.Dispose();$pictures++
        } catch {}
    }
    if(-not $process.HasExited){[void]$process.CloseMainWindow();if(-not $process.WaitForExit(15000)){$process.Kill();Write-Output 'Had to end the game process.'}}
    $missDir=Join-Path $sessionDir 'misses'
    $misses=@(Get-ChildItem -LiteralPath (Join-Path $root 'logs') -Filter 'vu0_miss_*.bin' -ErrorAction SilentlyContinue | Where-Object {$_.LastWriteTime -ge $sessionStart})
    if($misses.Count){New-Item -ItemType Directory -Force $missDir | Out-Null;$misses | Move-Item -Destination $missDir}
    Copy-Item -LiteralPath (Join-Path $root 'tc3_settings.ini') -Destination $sessionDir -ErrorAction SilentlyContinue
    # PresentMon cannot see the game end without elevation (its own warning), so it is stopped here; its rows reach
    # the file as it goes (a muted test: the capture ran to the session's last second).
    if($presentMonProcess) {
        Start-Sleep -Milliseconds 500
        & logman stop $presentMonTrace -ets 2>&1 | Out-Null                   # PresentMon sees its trace end and quits
        if(-not $presentMonProcess.WaitForExit(5000)){Stop-Process -Id $presentMonProcess.Id -Force -ErrorAction SilentlyContinue}
        $pmCsv=Join-Path $sessionDir 'presentmon.csv'
        $pmRows=if(Test-Path -LiteralPath $pmCsv){@(Get-Content -LiteralPath $pmCsv).Count - 1}else{0}
        $info.Add("presentmon: presentmon.csv, $pmRows presents (what reached the screen; E:\Download\Porting\tools\presentmon_seconds.py); messages in presentmon.log")
    }
    if($pipelineList){$info.Add("pipeline list: $(& $pipelineCount) entries at the end")}
    $info.Add("ended: $((Get-Date).ToString('yyyy-MM-dd HH:mm:ss')), after $([int]((Get-Date)-$sessionStart).TotalSeconds) s; $pictures pictures; $($misses.Count) VU0 code images saved")
    [IO.File]::WriteAllLines((Join-Path $sessionDir 'session.txt'),$info)
    Write-Output "Profiling session saved: $sessionDir"
    return
}
if($Seconds -le 0){return}
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class TcShot {
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
}
"@
[void][TcShot]::SetProcessDPIAware()   # otherwise a scaled desktop gives a cropped capture
$shotDir=Join-Path $root 'logs\pcsx2_shots';New-Item -ItemType Directory -Force $shotDir | Out-Null
$shotTimes=@($Shots.Split(',') | Where-Object {$_ -ne ''} | ForEach-Object {[double]$_} | Sort-Object)
$start=Get-Date
foreach($t in $shotTimes) {
    $wait=$t-((Get-Date)-$start).TotalSeconds
    if($wait -gt 0){Start-Sleep -Milliseconds ([int]($wait*1000))}
    if($process.HasExited){break}
    $process.Refresh();$h=$process.MainWindowHandle
    if($null -eq $h -or $h -eq [IntPtr]::Zero){continue}
    $r=New-Object TcShot+RECT;[void][TcShot]::GetWindowRect($h,[ref]$r)
    $w=$r.R-$r.L;$hh=$r.B-$r.T;if($w -le 0 -or $hh -le 0){continue}
    $bmp=New-Object System.Drawing.Bitmap $w,$hh
    $g=[System.Drawing.Graphics]::FromImage($bmp);$dc=$g.GetHdc()
    [void][TcShot]::PrintWindow($h,$dc,2);$g.ReleaseHdc($dc);$g.Dispose()
    $bmp.Save((Join-Path $shotDir ($(if($t -eq [Math]::Floor($t)){"{0}_{1:000}.png" -f $Name,[int]$t}else{"{0}_{1:000.0}.png" -f $Name,$t}))),[System.Drawing.Imaging.ImageFormat]::Png);$bmp.Dispose()
}
if($Burst) {   # 'second,count,x,y,w,h': <count> captures of one window patch as fast as they come, as BMP with the time in ms
    $b=$Burst.Split(',');$wait=[double]$b[0]-((Get-Date)-$start).TotalSeconds
    if($wait -gt 0){Start-Sleep -Milliseconds ([int]($wait*1000))}
    $process.Refresh();$h=$process.MainWindowHandle
    $r=New-Object TcShot+RECT;[void][TcShot]::GetWindowRect($h,[ref]$r);$w=$r.R-$r.L;$hh=$r.B-$r.T
    $burstDir=Join-Path $shotDir "$Name-burst";Remove-Item $burstDir -Recurse -Force -ErrorAction SilentlyContinue;New-Item -ItemType Directory -Force $burstDir | Out-Null
    $bmp=New-Object System.Drawing.Bitmap $w,$hh;$g=[System.Drawing.Graphics]::FromImage($bmp)
    $patch=New-Object System.Drawing.Rectangle ([int]$b[2]),([int]$b[3]),([int]$b[4]),([int]$b[5]);$clock=[Diagnostics.Stopwatch]::StartNew()
    [IO.File]::WriteAllText((Join-Path $burstDir 'start_unix_ms.txt'),[string][DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds())   # for tools\press_latency.py
    for($i=0;$i -lt [int]$b[1] -and -not $process.HasExited;$i++) {
        $dc=$g.GetHdc();[void][TcShot]::PrintWindow($h,$dc,2);$g.ReleaseHdc($dc);$ms=$clock.ElapsedMilliseconds
        $part=New-Object System.Drawing.Bitmap $patch.Width,$patch.Height,([System.Drawing.Imaging.PixelFormat]::Format24bppRgb)
        $pg=[System.Drawing.Graphics]::FromImage($part);$pg.DrawImage($bmp,0,0,$patch,[System.Drawing.GraphicsUnit]::Pixel);$pg.Dispose()
        $part.Save((Join-Path $burstDir ("{0:000}_{1:00000}.bmp" -f $i,$ms)),[System.Drawing.Imaging.ImageFormat]::Bmp);$part.Dispose()
    }
    $g.Dispose();$bmp.Dispose()
}
$wait=$Seconds-((Get-Date)-$start).TotalSeconds
if($wait -gt 0 -and -not $process.HasExited){[void]$process.WaitForExit([int]($wait*1000))}
if(-not $process.HasExited){[void]$process.CloseMainWindow();if(-not $process.WaitForExit(15000)){$process.Kill();Write-Output 'Had to end the game process.'}}
else{Write-Output "Game exited by itself, code $($process.ExitCode)."}
Select-String -LiteralPath $errLog -Pattern '\[gs-pcsx2\]|\[pcsx2-gs-bridge\] renderer' | Select-Object -Last 14 | ForEach-Object {$_.Line}
