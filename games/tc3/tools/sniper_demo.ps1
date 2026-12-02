# A muted scripted run to the third rolling demo, the night sniper sequence with its scope (2026-11-29). The pretend
# gun's Start at 20 s skips the logos and the movie, at 45 s and 60 s it ends the first two demos (the title, left
# alone, then starts the next one: the user's tip), at 75 s it skips the movie that comes back. The sniper demo runs
# from about 84 s to about 135 s. Pictures every 1.5 s from 86 s to 134 s in logs\pcsx2_shots\<name>_<seconds>.png.
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\sniper_demo.ps1 -Name <name> [-Set "A=1,B=2"]
param([Parameter(Mandatory=$true)][string]$Name, [string]$Set='', [int]$Seconds=138)
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
if (Get-Process ps2EntryRunner -ErrorAction SilentlyContinue) { 'GAME RUNNING: not started'; exit 1 }
$play = @(python -I E:\Download\Porting\tools\play_settings.py $root --args); $i = [Array]::IndexOf($play, '-Set'); $sw = $play[0..($i - 1)]; $extra = $play[$i + 1]
$press = (20, 45, 60, 75 | ForEach-Object { "$([int]($_*125)):6:8000" }) -join ';'
$shots = (0..32 | ForEach-Object { 86 + $_ * 1.5 }) -join ','
# A copy of the pipeline list, as shot_route.ps1: test runs with other renderer settings must not grow the real one.
if (-not (Test-Path logs\replay_pipelines.bin)) { Copy-Item config\pcsx2_pipelines.bin logs\replay_pipelines.bin }
$all = "$extra,TC2_MUTE=1,TC3_PCSX2_GS_PIPELINES=$root\logs\replay_pipelines.bin,TC3_GUNCON_PRESS=$press"
if ($Set) { $all += ",$Set" }
& powershell -NoProfile -ExecutionPolicy Bypass -File tools\run_pcsx2_gs.ps1 -Name $Name @sw -Background -Seconds $Seconds -Shots $shots -Set $all | Out-Null
"done: $Name"
