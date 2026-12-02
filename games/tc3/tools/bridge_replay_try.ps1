# Plays the demo dump through the bridge with a set of environment overrides and reports how far it got.
#   powershell -NoProfile -File tools\bridge_replay_try.ps1 -Label a -Set 'RRV_PCSX2_GS_PALTEX=0','TC3_PCSX2_GS_PRELOAD=0'
param([string]$Label='try',[string[]]$Set=@(),[string]$Renderer='vulkan',[int]$Seconds=45,
      [string]$Dump='logs\gs_dumps\tc3_demo.gs',[int]$PaceFrom=1380,[int]$StopAt=0)
$root=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$bridge='E:\Download\Porting\tools\downloads\fukami\build-pcsx2-gs-bridge\pcsx2-gs-bridge'
Get-ChildItem Env: | Where-Object {$_.Name -match '^(TC3_|RRV_)'} | ForEach-Object {Remove-Item -LiteralPath "Env:$($_.Name)"}
$env:VK_LOADER_LAYERS_DISABLE='~implicit~'
$env:TC3_PCSX2_GS_LOG=Join-Path $root "logs\bridge_try_$Label.pcsx2.log"
foreach($pair in $Set){$name,$value=$pair.Split('=',2);[Environment]::SetEnvironmentVariable($name,$value,'Process')}
$err=Join-Path $root "logs\bridge_try_$Label.err.log"
$p=Start-Process (Join-Path $root 'out\tools\pcsx2_bridge_replay.exe') -ArgumentList @("`"$bridge`"","`"$(Join-Path $root $Dump)`"",$Renderer,"$PaceFrom","$StopAt") -RedirectStandardError $err -RedirectStandardOutput (Join-Path $root "logs\bridge_try_$Label.out.log") -PassThru
[long]$peak=0;$sw=[Diagnostics.Stopwatch]::StartNew()
while(-not $p.HasExited -and $sw.Elapsed.TotalSeconds -lt $Seconds){Start-Sleep -Milliseconds 500;$p.Refresh();if(-not $p.HasExited -and $p.PrivateMemorySize64 -gt $peak){$peak=$p.PrivateMemorySize64}}
$state='exited by itself'
if(-not $p.HasExited){$state='still running at time limit (closed)';[void]$p.CloseMainWindow();if(-not $p.WaitForExit(8000)){$p.Kill()}}
$last=Get-Content $err | Select-String -Pattern '^vsync|^done' | Select-Object -Last 2 | ForEach-Object {$_.Line}
"{0}: {1}; peak {2:N0} MB; {3}" -f $Label,$state,($peak/1MB),($last -join ' | ')
