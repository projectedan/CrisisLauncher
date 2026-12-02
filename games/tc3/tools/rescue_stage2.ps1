# A muted scripted run into the Rescue Mission's Stage 2 (the night sniper stage with the search lights) through
# RESCUE MISSION > ONE STAGE TRIAL > STAGE 2 (2026-11-29; the route from the user). Uses its own copy of saves_test
# (logs\saves_test_now) and of the pipeline list.
# Gun 1: Start at 20, 24, 28 s; trigger on RESCUE MISSION (0.16, 0.80) at 36 s, ONE STAGE TRIAL (0.77, 0.15) at 42 s,
# STAGE 2 (0.32, 0.45) at 48 s; triggers at 56, 58 and 60 s shoot the film away. Play from about 64 s.
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\rescue_stage2.ps1 -Name <name> [-Seconds 110]
#       [-Aim "64:u:v;70:u:v"] [-Press "66:1.5:8;72:0.05:2000"] [-Shots "66,68"] [-Set "A=1,B=2"]
# -Aim: where gun 1 points from then on (seconds:u:v in the 4:3 picture), added to the menu aims.
# -Press: extra presses, seconds:held seconds:hex mask (2000 trigger, 8 the action button A = hide, 8000 Start).
param([Parameter(Mandatory=$true)][string]$Name, [int]$Seconds=110, [string]$Aim='', [string]$Press='', [string]$Shots='', [string]$Set='')
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
if (Get-Process ps2EntryRunner -ErrorAction SilentlyContinue) { 'GAME RUNNING: not started'; exit 1 }
if (-not (Test-Path logs\saves_test_now)) { Copy-Item saves_test logs\saves_test_now -Recurse }
if (-not (Test-Path logs\replay_pipelines.bin)) { Copy-Item config\pcsx2_pipelines.bin logs\replay_pipelines.bin }
$p = @(); foreach ($t in 20, 24, 28) { $p += "$([int]($t*125)):6:8000" }; foreach ($t in 36, 42, 48, 56, 58, 60) { $p += "$([int]($t*125)):6:2000" }
foreach ($e in ($Press.Split(';') | Where-Object { $_ -ne '' })) {
    $f = $e.Split(':'); $p += "$([int]([double]$f[0]*125)):$([Math]::Max(1,[int]([double]$f[1]*125))):$($f[2])"
}
$aims = '0:0.16:0.80;39:0.77:0.15;45:0.32:0.45;52:0.5:0.5'
if ($Aim) { $aims += ";$Aim" }
$play = @(python -I E:\Download\Porting\tools\play_settings.py $root --args); $i = [Array]::IndexOf($play, '-Set'); $sw = $play[0..($i - 1)]; $extra = $play[$i + 1]
$all = "$extra,TC2_MUTE=1,TC3_PCSX2_GS_PIPELINES=$root\logs\replay_pipelines.bin,TC3_SAVES=$root\logs\saves_test_now,TC3_GUNCON_AIM=$aims,TC3_GUNCON_PRESS=$($p -join ';')"
if ($Set) { $all += ",$Set" }
$more = @(); if ($Shots) { $more = @('-Shots', $Shots) }
& powershell -NoProfile -ExecutionPolicy Bypass -File tools\run_pcsx2_gs.ps1 -Name $Name @sw -Background -Seconds $Seconds @more -Set $all | Out-Null
"done: logs\$Name"
