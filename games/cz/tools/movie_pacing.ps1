# Silent live runs of one or more game builds, alternately, and how the intro movie paced in each (the movie is
# the stretch where about 0.44 MB a field goes to the GS). Usage:
#   powershell -NoProfile -File tools\movie_pacing.ps1 -Variants "old=logs\ab\a.exe|;new=logs\ab\b.exe|TC3_VIF1_THREADS=4" [-Rounds 2] [-Seconds 60]
# Every run gets TC2_MUTE=1 (the user hears live runs). The exe in out\game is left as the last variant's.
param([Parameter(Mandatory)][string]$Variants, [int]$Rounds=2, [int]$Seconds=60)
$root=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$exe=Join-Path $root 'out\game\ps2xRuntime\ps2EntryRunner.exe'
$list=@(); foreach($v in $Variants.Split(';')) { $name,$rest=$v.Split('=',2); $file,$set=$rest.Split('|',2); $list+=,@($name,$file,$set) }
for($round=0;$round -lt $Rounds;$round++) {
    foreach($build in $list) {
        if(Get-Process ps2EntryRunner -ErrorAction SilentlyContinue) { 'the game is running: stopped'; return }
        if($build[1]) { Copy-Item (Join-Path $root $build[1]) $exe -Force }
        $set='TC2_MUTE=1'; if($build[2]) { $set+=','+$build[2] }
        $name="mp_$($build[0])_$round"
        & powershell -NoProfile -File (Join-Path $PSScriptRoot 'run_pcsx2_gs.ps1') -Name $name -Renderer vulkan -Fast -Background -Seconds $Seconds -Set $set | Out-Null
        $rows=Select-String -Path (Join-Path $root "logs\$name.err.log") -Pattern '\[gs-pcsx2\] fields/s' | ForEach-Object {
            $l=$_.Line
            [pscustomobject]@{ fs=[double][regex]::Match($l,'fields/s=([\d\.]+)').Groups[1].Value; mb=[double][regex]::Match($l,'MBperField=([\d\.]+)').Groups[1].Value; gap=[double][regex]::Match($l,'worstGapMs=([\d\.]+)').Groups[1].Value } }
        $movie=@($rows | Where-Object { $_.mb -ge 0.3 -and $_.mb -le 0.6 })
        '{0,-12} movie {1,2} s: {2} s with a gap over 60 ms, worst gap {3} ms, lowest rate {4}/s' -f "$($build[0]) #$round",$movie.Count,@($movie | Where-Object { $_.gap -gt 60 }).Count,($movie | Measure-Object gap -Maximum).Maximum,($movie | Measure-Object fs -Minimum).Minimum
    }
}
