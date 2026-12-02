# Records a PCSX2 GS dump (.gs) from the development build (out\game), using the reference profile's settings and the
# benchmark input (card selection, intro skip). Diagnostic only; see src/game/tc3_gs_dump.cpp.
#   powershell -NoProfile -File tools\record_gs_dump.ps1 -Name tc3_demo -VSyncs 2600
param(
    [ValidatePattern('^[A-Za-z0-9_-]+$')][string]$Name='tc3_demo',
    [int]$VSyncs=2600,
    [int]$TimeoutSeconds=240
)
$ErrorActionPreference='Stop'
$root=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$profile=Get-Content -LiteralPath (Join-Path $PSScriptRoot 'reference_profile.json') -Raw | ConvertFrom-Json
$exe=Join-Path $root 'out\game\ps2xRuntime\ps2EntryRunner.exe'
$elf=Join-Path $root 'build\disc\SLUS_206.45'
if(Get-Process ps2EntryRunner -ErrorAction SilentlyContinue){throw 'The game is already running.'}
Get-ChildItem Env: | Where-Object {$_.Name -match '^(TC3_|HCTP_|VENDETTA_|WOTM_|PS2X_)'} | ForEach-Object {Remove-Item -LiteralPath "Env:$($_.Name)"}
foreach($property in $profile.environment.PSObject.Properties){[Environment]::SetEnvironmentVariable($property.Name,[string]$property.Value,'Process')}
$env:TC3_GS_VK_SHADERS=Join-Path $root "out\reference\$($profile.id)\shaders"
$env:TC3_BENCH_DEMO='1'
$dumpDir=Join-Path $root 'logs\gs_dumps'
New-Item -ItemType Directory -Force $dumpDir | Out-Null
$dump=Join-Path $dumpDir "$Name.gs"
$env:TC3_GS_DUMP=$dump
$env:TC3_GS_DUMP_VSYNCS="$VSyncs"
$outLog=Join-Path $root "logs\$Name.out.log"
$errLog=Join-Path $root "logs\$Name.err.log"
$process=Start-Process -FilePath $exe -ArgumentList ('"'+$elf+'"') -WorkingDirectory (Split-Path $elf) -RedirectStandardOutput $outLog -RedirectStandardError $errLog -WindowStyle Normal -PassThru
$deadline=(Get-Date).AddSeconds($TimeoutSeconds)
$done=$false
while(-not $process.HasExited -and (Get-Date) -lt $deadline) {
    Start-Sleep -Seconds 2
    if(Select-String -LiteralPath $errLog -Pattern '\[gs-dump\] finished' -Quiet){$done=$true;break}
}
if(-not $process.HasExited){[void]$process.CloseMainWindow();if(-not $process.WaitForExit(10000)){$process.Kill()}}
Select-String -LiteralPath $errLog -Pattern '\[gs-dump\]' | ForEach-Object {$_.Line}
if(Test-Path -LiteralPath $dump){"{0}: {1:N0} bytes" -f $dump,(Get-Item -LiteralPath $dump).Length}
if(-not $done){Write-Output 'Recording did not reach its VSync limit.'}
