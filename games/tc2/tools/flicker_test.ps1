# One-frame flicker test (Time Crisis II): a scripted background run to the idle first room, 900 fast captures of a
# patch with the partner character in it, then tools\burst_flicker.py counts the one-frame jumps.
#   powershell -NoProfile -File tools\flicker_test.ps1 -Name fl_a -Extra "TC3_VU0_DEFER=0"
# Baseline on the 14:47 build of 2026-11-16: 10 jumps in 13.7 s (about 44 a minute).
param([Parameter(Mandatory)][string]$Name,[string]$Extra='',[switch]$NoFast)   # -NoFast: without the speed options
$fast=@(); if(-not $NoFast){$fast=@('-Fast')}
$root=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$spu='E:\Download\Porting\tools\downloads\fukami\build-tc3-pcsx2-spu2'
$set="TC3_VU1_P31_NATIVE=0,TC3_MPEG_LAZY=1,TC3_MPEG_OPEN_GOP=1,TC3_MPEG_CLIP_GRID=1,TC3_MOVIE_AUDIO_NTSC=1,TC3_GS_FLUSH_KB=256,TC3_IOP_QUANTUM=4096,TC3_VSYNC_LOCK=1,TC3_GS_EARLY_SEND=1,TC3_REC_PROFILE=0,TC3_SPU2_PCSX2=$spu,TC3_PAD_SCRIPT=8.0:cross;8.3:;12.0:start;12.3:;18.0:cross;18.3:;44.0:cross;44.3:;54.0:cross;54.3:;64.0:cross;64.3:;74.0:cross;74.3:;90.0:cross;90.3:;100.0:cross;100.3:;110.0:cross;110.3:"
if($Extra){$set="$set,$Extra"}
powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'run_pcsx2_gs.ps1') -Name $Name @fast -Scale 2 -Window 960x720 -Renderer vulkan -Background -Seconds 150 -Shots 121 -Burst '122,900,480,90,440,300' -Set $set 2>&1 | Out-Null
$err=Join-Path $root "logs\$Name.err.log"
Select-String -LiteralPath $err -Pattern 'gs-pcsx2\] fields/s=([\d.]+)' | Select-Object -Last 1 | ForEach-Object { "$Name [$Extra]: fields/s " + $_.Matches[0].Groups[1].Value }
Select-String -LiteralPath $err -Pattern 'missing-target|tc3:crash' | Select-Object -First 2 | ForEach-Object { $_.Line.Substring(0,[Math]::Min(150,$_.Line.Length)) }
python -I (Join-Path $PSScriptRoot 'burst_flicker.py') (Join-Path $root "logs\pcsx2_shots\$Name-burst") 3.0 | Select-Object -First 1
