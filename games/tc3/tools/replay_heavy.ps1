# Replays saved drawing chains of a heavy scene in place of the game's own, muted, and prints the drawing thread's
# time a chain (2026-11-28). The picture is nonsense (the game's textures do not belong to the chains) but the
# drawing thread does those chains' work, so a change to the drawing path can be timed without playing to the scene.
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\replay_heavy.ps1 -Name <name> [-Scene stage2|square] [-Seconds 45] [-Set "A=1,B=2"]
# The chains are the incidents of the session 20261127_175935 (game data: local only). Uses a copy of the pipeline
# list (logs\replay_pipelines.bin) so the nonsense pictures add nothing to the project's list.
param([Parameter(Mandatory=$true)][string]$Name, [string]$Scene='stage2', [int]$Seconds=45, [string]$Set='')
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
if (Get-Process ps2EntryRunner -ErrorAction SilentlyContinue) { 'GAME RUNNING: not started'; exit 1 }
$I = Join-Path $root 'logs\sessions\20261127_175935\incidents'
$chains = if ($Scene -eq 'square') { '20261127_180016_06_chain_49187.bin', '20261127_180016_06_chain_49188.bin', '20261127_180016_06_chain_49189.bin' }
          else { '20261127_180016_14_chain_77451.bin', '20261127_180016_14_chain_77452.bin', '20261127_180016_14_chain_77453.bin' }
$files = ($chains | ForEach-Object { Join-Path $I $_ }) -join '|'
if (-not (Test-Path logs\replay_pipelines.bin)) { Copy-Item config\pcsx2_pipelines.bin logs\replay_pipelines.bin }
$play = @(python -I E:\Download\Porting\tools\play_settings.py $root --args); $i = [Array]::IndexOf($play, '-Set'); $sw = $play[0..($i - 1)]; $extra = $play[$i + 1]
$all = "$extra,TC2_MUTE=1,TC3_PCSX2_GS_PIPELINES=$root\logs\replay_pipelines.bin,TC3_VIF1_CHAIN_REPLAY=$files"
if ($Set) { $all += ",$Set" }
& powershell -NoProfile -ExecutionPolicy Bypass -File tools\run_pcsx2_gs.ps1 -Name $Name @sw -Background -Seconds $Seconds -Set $all | Out-Null
$w = Select-String -Path "logs\$Name.err.log" -Pattern 'vif1-async\] chains=(\d+) workMsPerChain=([\d.]+)' | ForEach-Object { [double]$_.Matches[0].Groups[2].Value } | Select-Object -Last 8
'{0,-10} {1}: drawing {2:N2} ms a chain (last 8 two-second averages: {3})' -f $Name, $Scene, (($w | Sort-Object)[[int]($w.Count / 2)]), (($w | ForEach-Object { '{0:N2}' -f $_ }) -join ' ')
