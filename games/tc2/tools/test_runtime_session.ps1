$env:VK_LAYER_PATH='E:\Download\Porting\tools\VulkanSDK\1.4.363.1\Bin'
$env:VK_LOADER_LAYERS_DISABLE='~implicit~'
$env:TC3_VK_CONNECTED='1'
$env:TC3_VK_PERSISTENT='1'
$env:TC3_VK_STREAMING='1'
$env:TC3_VK_RUNTIME_SESSION='1'
$cases=@(@('demo0','gs_capture_defclear.bin',0),@('demo1','gs_capture_defclear.bin',1),@('demo2','gs_capture_defclear.bin',2),@('title','gs_capture_title2.bin',0),@('movie1','gs_capture_movie.bin',1),@('movie3','gs_capture_movie.bin',3))
foreach ($case in $cases) {
 $name=$case[0]; $capture=$case[1]; $frame=$case[2]
 Remove-Item Env:\TC3_VK_SKIP_ORACLE -ErrorAction SilentlyContinue
 & out\vulkan_test\gs_fullframe_compare.exe "logs\$capture" "logs\vk_runtime_$name" out\vulkan_test 16 $frame > "logs\vk_runtime_$name.txt" 2> "logs\vk_runtime_${name}_validation.txt"
 if ($LASTEXITCODE) {Get-Content "logs\vk_runtime_${name}_validation.txt" -Tail 4;exit $LASTEXITCODE}
 $metrics=Get-Content "logs\vk_runtime_$name.txt" -Raw
 $expected=@{demo0=8;demo1=4;demo2=11;title=0;movie1=0;movie3=0}[$name]
 if ($metrics -notmatch "pixelsDifferent=$expected pixelsOver2=0 pixelsOver8=0" -or $metrics -notmatch 'alphaMismatch=0' -or $metrics -notmatch 'validationErrors=0') {throw "Image regression: $name"}
 $env:TC3_VK_SKIP_ORACLE='1' 
 & out\vulkan_test\gs_fullframe_compare.exe "logs\$capture" "logs\vk_runtime_nocpu_$name" out\vulkan_test 16 $frame > "logs\vk_runtime_nocpu_$name.txt" 2> "logs\vk_runtime_nocpu_${name}_validation.txt"
 if ($LASTEXITCODE) {Get-Content "logs\vk_runtime_nocpu_${name}_validation.txt" -Tail 4;exit $LASTEXITCODE}
 $with=(Get-FileHash "logs\vk_runtime_${name}_gpu.rgba").Hash
 $without=(Get-FileHash "logs\vk_runtime_nocpu_${name}_gpu.rgba").Hash
 if ($with -ne $without) {throw "Reference dependency: $name"}
 $baseline="logs\vk_streaming_${name}_gpu.rgba"
 if (Test-Path $baseline) {if ((Get-FileHash $baseline).Hash -ne $with) {throw "History replay regression: $name"};"$name streamingVsRuntimeExactRGBA=True"}
 "$name referenceOnVsOffExactRGBA=True"
 Get-Content "logs\vk_runtime_$name.txt" | Select-String 'pixelsDifferent|validationErrors'
 Get-Content "logs\vk_runtime_nocpu_$name.txt" | Select-String 'cpuFrame=|gpuFrame=|stream|cpuOriginal|validationErrors'
}

# A timeline gate holds the GPU until all slots are occupied. Busy must preserve queued data.
$env:TC3_VK_SKIP_ORACLE='1'
$env:TC3_VK_STREAM_STRESS='1'
& out\vulkan_test\gs_fullframe_compare.exe logs\gs_capture_defclear.bin logs\vk_runtime_gate out\vulkan_test 4 2 > logs\vk_runtime_gate.txt 2> logs\vk_runtime_gate_validation.txt
if ($LASTEXITCODE) {Get-Content logs\vk_runtime_gate_validation.txt -Tail 6;exit $LASTEXITCODE}
$gate=Get-Content logs\vk_runtime_gate.txt -Raw
if ($gate -notmatch 'accepted=12 busyReturns=[1-9][0-9]*' -or $gate -notmatch 'gateTest=1' -or $gate -notmatch 'validationErrors=0') {throw 'Backpressure path not exercised'}
if ((Get-FileHash logs\vk_runtime_gate_gpu.rgba).Hash -ne (Get-FileHash logs\vk_persistent_nocpu_demo2_gpu.rgba).Hash) {throw 'Backpressure changed output'}
'Forced backpressure: Busy exercised, RGBA unchanged, validationErrors=0'
Remove-Item Env:\TC3_VK_STREAM_STRESS
# Reject before any submission when the diagnostic payload limit is too small.
$env:TC3_VK_STREAM_UPLOAD_LIMIT='64'
& out\vulkan_test\gs_fullframe_compare.exe logs\gs_capture_defclear.bin logs\vk_runtime_capacity out\vulkan_test 1 0 > logs\vk_runtime_capacity.txt 2> logs\vk_runtime_capacity_validation.txt
if ($LASTEXITCODE -ne 1 -or (Get-Content logs\vk_runtime_capacity_validation.txt -Raw) -notmatch 'capacities; accepted=0') {throw 'Capacity guard failed'}
Remove-Item Env:\TC3_VK_STREAM_UPLOAD_LIMIT
'Capacity guard: oversized frame rejected before submission'
$uploads=Get-Content logs\vk_runtime_nocpu_demo2.txt -Raw
if ($uploads -notmatch 'streamFrame=0 atlasUploadBytes=2129920' -or $uploads -notmatch 'streamFrame=1 atlasUploadBytes=32768' -or $uploads -notmatch 'streamFrame=2 atlasUploadBytes=0') {throw 'Demo atlas upload regression'}
'First-use uploads: demo 2129920 / 32768 / 0 bytes'

& out\vulkan_test\gs_runtime_session_test.exe out\vulkan_test > logs\runtime_session_lifecycle.txt 2> logs\runtime_session_lifecycle_validation.txt
if ($LASTEXITCODE) {Get-Content logs\runtime_session_lifecycle_validation.txt -Tail 8;exit $LASTEXITCODE}
Get-Content logs\runtime_session_lifecycle.txt
