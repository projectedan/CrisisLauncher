# Timing experiments on the generated vertex code (third_party\vu1_codegen\vu1_recomp.py, TC2_VU1_TRY): for each word,
# generate with that ingredient taken out, build, bench, and print the totals. The code these make is WRONG on purpose
# (the bench says the packets differ): it only shows what the ingredient costs. The last step generates and builds
# the normal code again. Usage: powershell -NoProfile -File tools\try_vu1.ps1 -Words noclamp,fastmadd,nolimit
param([string[]]$Words=@('noclamp','fastmadd','nolimit'))
$root=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
Set-Location $root
function Build-And-Bench([string]$label) {
    cmd /d /c tools\build_game.bat 2>&1 | Out-File -Encoding utf8 logs\build_try.txt
    if(-not (Select-String -Path logs\build_try.txt -Pattern 'Linking CXX executable' -Quiet)){ "${label}: BUILD FAILED (logs\build_try.txt)"; return }
    $lines=& powershell -NoProfile -File (Join-Path $PSScriptRoot 'bench.ps1') -Runs 2
    "$label"
    $lines | Where-Object { $_ -match 'frames: total' } | ForEach-Object { "    $_" }
}
foreach($word in ($Words | ForEach-Object {$_.Split(',')})) {
    $env:TC2_VU1_TRY=$word
    python -I tools\generate_vu1.py | Out-Null
    $env:TC2_VU1_TRY=$null
    Build-And-Bench "without: $word"
}
python -I tools\generate_vu1.py | Out-Null
Build-And-Bench 'normal code (restored)'
