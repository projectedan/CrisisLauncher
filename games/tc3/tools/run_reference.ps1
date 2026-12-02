param(
    [ValidateSet('Play','Benchmark','FullMovieCheck')][string]$Mode='Play',
    [ValidatePattern('^[A-Za-z0-9_-]+$')][string]$Name='reference',
    [switch]$Inspect
)
$ErrorActionPreference='Stop'
$root=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$profilePath=Join-Path $PSScriptRoot 'reference_profile.json'
$profile=Get-Content -LiteralPath $profilePath -Raw | ConvertFrom-Json
$snapshot=Join-Path $root "out\reference\$($profile.id)"
$receiptPath=Join-Path $snapshot 'receipt.json'
if(-not(Test-Path -LiteralPath $receiptPath)){throw 'Reference snapshot missing. See docs/REFERENCE_BUILD.md.'}
$receipt=Get-Content -LiteralPath $receiptPath -Raw | ConvertFrom-Json
if((Get-FileHash -LiteralPath $profilePath -Algorithm SHA256).Hash.ToLowerInvariant() -ne $receipt.profile_sha256){throw 'Profile changed after freezing; refusing an unlabelled configuration.'}
foreach($entry in $receipt.runtime_files) {
    $file=Join-Path $snapshot $entry.path
    if(-not(Test-Path -LiteralPath $file)){throw "Missing reference file: $($entry.path)"}
    if((Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash.ToLowerInvariant() -ne $entry.sha256){throw "Reference file changed: $($entry.path)"}
}
$elf=Join-Path $root 'build\disc\SLUS_206.45'
if(-not(Test-Path -LiteralPath $elf)){throw 'Player-supplied executable missing from build\disc.'}
# Process-local cleanup: old diagnostic/experiment variables cannot leak into this run.
Get-ChildItem Env: | Where-Object {$_.Name -match '^(TC3_|HCTP_|VENDETTA_|WOTM_|PS2X_)'} | ForEach-Object {Remove-Item -LiteralPath "Env:$($_.Name)"}
foreach($variable in 'VK_INSTANCE_LAYERS','VK_LOADER_LAYERS_ENABLE','VK_LOADER_DEBUG','VK_LAYER_SETTINGS_PATH','VK_ADD_LAYER_PATH','VK_LAYER_PATH') {
    Remove-Item -LiteralPath "Env:$variable" -ErrorAction SilentlyContinue
}
foreach($property in $profile.environment.PSObject.Properties){[Environment]::SetEnvironmentVariable($property.Name,[string]$property.Value,'Process')}
$env:TC3_GS_VK_SHADERS=Join-Path $snapshot 'shaders'
$env:TC3_REFERENCE_ID=$profile.id
if($Mode -ne 'Play') {
    $env:TC3_BENCH_DEMO='1'
    if($Mode -eq 'FullMovieCheck'){$env:TC3_BENCH_FULL_MOVIE='1';$env:TC3_MPEG_TIMING='1'}
}
$resolved=[ordered]@{}
Get-ChildItem Env: | Where-Object {$_.Name -match '^(TC3_|HCTP_|VENDETTA_|WOTM_|PS2X_|VK_LAYER|VK_INSTANCE|VK_LOADER)'} | Sort-Object Name | ForEach-Object {$resolved[$_.Name]=$_.Value}
if($Inspect) {
    [ordered]@{reference=$profile.id;mode=$Mode;executable=(Join-Path $snapshot 'runtime\ps2EntryRunner.exe');environment=$resolved} | ConvertTo-Json -Depth 5
    return
}
$outLog=Join-Path $root "logs\${Name}.out.log"
$errLog=Join-Path $root "logs\${Name}.err.log"
$exe=Join-Path $snapshot 'runtime\ps2EntryRunner.exe'
$existing=Get-Process ps2EntryRunner -ErrorAction SilentlyContinue | Where-Object {$_.Path -eq $exe}
if($existing){throw "Reference already running (PID $($existing.Id -join ', '))."}
$process=Start-Process -FilePath $exe -ArgumentList ('"'+$elf+'"') -WorkingDirectory (Split-Path $elf) -RedirectStandardOutput $outLog -RedirectStandardError $errLog -WindowStyle Normal -PassThru
$session=[ordered]@{reference=$profile.id;mode=$Mode;pid=$process.Id;started_utc=[DateTime]::UtcNow.ToString('o');executable=$exe;profile_sha256=$receipt.profile_sha256;environment=$resolved;stdout=$outLog;stderr=$errLog}
$session | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $root "logs\${Name}.session.json")
Write-Output "Reference: $($profile.id) | Mode: $Mode | PID: $($process.Id)"
Write-Output "Logs: $outLog and $errLog"
