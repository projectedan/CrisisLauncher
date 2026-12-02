$ErrorActionPreference='Stop'
$launcher=Join-Path $PSScriptRoot 'run_reference.ps1'
foreach($mode in 'Play','Benchmark','FullMovieCheck') {
    $env:TC3_VU0_NATIVE='0';$env:TC3_VU1_CONST_CACHE='1';$env:TC3_GS_BULK_SEED='1';$env:TC3_GS_QUEUE_BURST='1'
    $env:TC3_PAD_SCRIPT='bad';$env:TC3_BENCH_FULL_MOVIE='1';$env:TC3_VIF_UNPACK_VERIFY='1';$env:PS2X_REFERENCE_POISON='1'
    $env:VK_INSTANCE_LAYERS='bad';$env:VK_LOADER_LAYERS_ENABLE='bad'
    $result=(& $launcher -Mode $mode -Inspect | Out-String | ConvertFrom-Json)
    $e=$result.environment
    foreach($name in 'TC3_VU1_CONST_CACHE','TC3_GS_BULK_SEED','TC3_GS_QUEUE_BURST','TC3_PAD_SCRIPT','TC3_VIF_UNPACK_VERIFY','PS2X_REFERENCE_POISON','VK_INSTANCE_LAYERS','VK_LOADER_LAYERS_ENABLE') {
        if($e.PSObject.Properties.Name -contains $name){throw "Inherited variable leaked: $name"}
    }
    if($e.TC3_VU0_NATIVE -ne '1' -or $e.TC3_VIF_UNPACK_FAST -ne '1' -or $e.TC3_VU1_READY_PROOF -ne '1' -or $e.TC3_GS_BACKPRESSURE -ne '1' -or $e.TC3_GS_VK_VALIDATION -ne '0'){throw 'Reference settings mismatch'}
    if($mode -eq 'Play' -and ($e.PSObject.Properties.Name -contains 'TC3_BENCH_DEMO')){throw 'Play inherited automation'}
    if($mode -eq 'Benchmark' -and ($e.TC3_BENCH_DEMO -ne '1' -or ($e.PSObject.Properties.Name -contains 'TC3_BENCH_FULL_MOVIE'))){throw 'Benchmark input mismatch'}
    if($mode -eq 'FullMovieCheck' -and ($e.TC3_BENCH_DEMO -ne '1' -or $e.TC3_BENCH_FULL_MOVIE -ne '1' -or $e.TC3_MPEG_TIMING -ne '1')){throw 'Full movie input mismatch'}
    Write-Output "$mode profile passed: hashes checked, settings fixed, inherited experiments cleared"
}
