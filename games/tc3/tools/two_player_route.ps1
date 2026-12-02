# A muted scripted run into two-player story mode (split screen, Stage 1) with a second pretend gun (2026-11-29).
# Gun 1: Start at 20, 24, 28 s; trigger on ARCADE (0.31, 0.43) at 36 s, TWO PLAYER (0.76, 0.15) at 42 s, STORY MODE
# (0.31, 0.43) at 48 s and again at 54 and 60 s through the film; the split screen plays from about 63 s. The second
# gun is plugged in at 30 s (TC3_GUNCON2). From 64 s gun 1 fires nine shots 5 frames apart, then reloads, over and over.
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\two_player_route.ps1 -Name <name> [-Seconds 100]
#       [-Aim "64:0.25:0.5;70:0.25:0.25"] [-Shots "66,67"] [-Set "A=1,B=2"]
# -Aim: where gun 1 points from 64 s on (seconds:u:v, in the whole 4:3 picture), added to the menu aims.
param([Parameter(Mandatory=$true)][string]$Name, [int]$Seconds=100, [string]$Aim='', [string]$Shots='', [string]$Set='')
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
if (Get-Process ps2EntryRunner -ErrorAction SilentlyContinue) { 'GAME RUNNING: not started'; exit 1 }
if (-not (Test-Path logs\saves_test_copy)) { Copy-Item saves_test logs\saves_test_copy -Recurse }
if (-not (Test-Path logs\replay_pipelines.bin)) { Copy-Item config\pcsx2_pipelines.bin logs\replay_pipelines.bin }
$p = @(); foreach ($t in 20, 24, 28) { $p += "$([int]($t*125)):6:8000" }; foreach ($t in 36, 42, 48, 54, 60) { $p += "$([int]($t*125)):6:2000" }
for ($r = 64 * 125; $r -lt ($Seconds - 2) * 125; $r += 130) {
    for ($k = 0; $k -lt 9; $k++) { $p += "$($r + $k * 10):4:2000" }
    $p += "$($r + 100):20:8"
}
$aims = '0:0.31:0.43;39:0.76:0.15;45:0.31:0.43'
if ($Aim) { $aims += ";$Aim" }
$play = @(python -I E:\Download\Porting\tools\play_settings.py $root --args); $i = [Array]::IndexOf($play, '-Set'); $sw = $play[0..($i - 1)]; $extra = $play[$i + 1]
$all = "$extra,TC2_MUTE=1,TC3_PCSX2_GS_PIPELINES=$root\logs\replay_pipelines.bin,TC3_SAVES=$root\logs\saves_test_copy,TC3_GUNCON_AIM=$aims,TC3_GUNCON_PRESS=$($p -join ';'),TC3_GUNCON2=3750"
if ($Set) { $all += ",$Set" }
$more = @(); if ($Shots) { $more = @('-Shots', $Shots) }
& powershell -NoProfile -ExecutionPolicy Bypass -File tools\run_pcsx2_gs.ps1 -Name $Name @sw -Background -Seconds $Seconds @more -Set $all | Out-Null
"done: logs\$Name"
