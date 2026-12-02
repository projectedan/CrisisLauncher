# A muted scripted run into Stage 1 of the arcade story with bursts of shots, for timing a shot's cost without a
# player (2026-11-28). The gun is aimed at one point (0.31, 0.43 of the picture: the main menu's ARCADE, then ONE
# PLAYER, then STORY MODE all sit under it); Start at 20, 24 and 28 s, a trigger pull every 6 s from 36 s walks the
# menus, play begins near 63 s. From 64 s: nine shots 5 frames apart, then the gun's A (reload), again and again.
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\shot_route.ps1 -Name <name> [-Seconds 112] [-Set "A=1,B=2"]
# Writes logs\<name>\frames.txt and game_thread.txt (the game thread sampler), and copies the linker map there:
#   python -I tools\profile_session.py logs\<name> 64 110 --spikes 7
param([Parameter(Mandatory=$true)][string]$Name, [int]$Seconds=112, [string]$Set='', [string]$Shots='', [string]$Exe='')   # -Exe: another build (the split one: out\game_split\ps2xRuntime\ps2EntryRunner.exe)
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
if (Get-Process ps2EntryRunner -ErrorAction SilentlyContinue) { 'GAME RUNNING: not started'; exit 1 }
if (-not (Test-Path logs\saves_test_copy)) { Copy-Item saves_test logs\saves_test_copy -Recurse }
if (-not (Test-Path logs\replay_pipelines.bin)) { Copy-Item config\pcsx2_pipelines.bin logs\replay_pipelines.bin }
$p = @(); foreach ($t in 20, 24, 28) { $p += "$([int]($t*125)):6:8000" }; foreach ($t in 36, 42, 48, 54) { $p += "$([int]($t*125)):6:2000" }
for ($r = 64 * 125; $r -lt ($Seconds - 2) * 125; $r += 130) {
    for ($k = 0; $k -lt 9; $k++) { $p += "$($r + $k * 10):4:2000" }
    $p += "$($r + 100):20:8"
}
$press = $p -join ';'
$play = @(python -I E:\Download\Porting\tools\play_settings.py $root --args); $i = [Array]::IndexOf($play, '-Set'); $sw = $play[0..($i - 1)]; $extra = $play[$i + 1]
New-Item -ItemType Directory -Force "logs\$Name" | Out-Null
$all = "$extra,TC2_MUTE=1,TC3_PCSX2_GS_PIPELINES=$root\logs\replay_pipelines.bin,TC3_SAVES=$root\logs\saves_test_copy,TC3_VIF1_TRACE=$root\logs\$Name\frames.txt,TC3_PROFILE_SESSION=$root\logs\$Name\game_thread.txt,TC3_GUNCON_AIM=0:0.31:0.43,TC3_GUNCON_PRESS=$press"
if ($Set) { $all += ",$Set" }
$more = @(); if ($Shots) { $more = @('-Shots', $Shots) }; if ($Exe) { $more += @('-Exe', $Exe) }
& powershell -NoProfile -ExecutionPolicy Bypass -File tools\run_pcsx2_gs.ps1 -Name $Name @sw -Background -Seconds $Seconds @more -Set $all | Out-Null
Copy-Item out\game\ps2xRuntime\ps2EntryRunner.map "logs\$Name\" -Force
"done: logs\$Name"
