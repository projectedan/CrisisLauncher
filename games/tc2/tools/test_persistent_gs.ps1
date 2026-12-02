$env:VK_LAYER_PATH='E:\Download\Porting\tools\VulkanSDK\1.4.363.1\Bin'
$env:VK_LOADER_LAYERS_DISABLE='~implicit~'
$env:TC3_VK_CONNECTED='1'
$env:TC3_VK_PERSISTENT='1'
$cases=@(@('demo0','gs_capture_defclear.bin',0),@('demo1','gs_capture_defclear.bin',1),@('demo2','gs_capture_defclear.bin',2),@('title','gs_capture_title2.bin',0),@('movie1','gs_capture_movie.bin',1),@('movie3','gs_capture_movie.bin',3))
foreach ($case in $cases) {
 $name=$case[0]; $capture=$case[1]; $frame=$case[2]
 Remove-Item Env:\TC3_VK_SKIP_ORACLE -ErrorAction SilentlyContinue
 & out\vulkan_test\gs_fullframe_compare.exe "logs\$capture" "logs\vk_persistent_$name" out\vulkan_test 16 $frame > "logs\vk_persistent_$name.txt" 2> "logs\vk_persistent_${name}_validation.txt"
 if ($LASTEXITCODE) {Get-Content "logs\vk_persistent_${name}_validation.txt" -Tail 4;exit $LASTEXITCODE}
 $metrics=Get-Content "logs\vk_persistent_$name.txt" -Raw
 $expected=@{demo0=8;demo1=4;demo2=11;title=0;movie1=0;movie3=0}[$name]
 if ($metrics -notmatch "pixelsDifferent=$expected pixelsOver2=0 pixelsOver8=0" -or $metrics -notmatch 'alphaMismatch=0' -or $metrics -notmatch 'validationErrors=0') {throw "Image regression: $name"}
 $env:TC3_VK_SKIP_ORACLE='1' 
 & out\vulkan_test\gs_fullframe_compare.exe "logs\$capture" "logs\vk_persistent_nocpu_$name" out\vulkan_test 16 $frame > "logs\vk_persistent_nocpu_$name.txt" 2> "logs\vk_persistent_nocpu_${name}_validation.txt"
 if ($LASTEXITCODE) {Get-Content "logs\vk_persistent_nocpu_${name}_validation.txt" -Tail 4;exit $LASTEXITCODE}
 $with=(Get-FileHash "logs\vk_persistent_${name}_gpu.rgba").Hash
 $without=(Get-FileHash "logs\vk_persistent_nocpu_${name}_gpu.rgba").Hash
 if ($with -ne $without) {throw "Reference dependency: $name"}
 $baseline="logs\vk_connected_${name}_gpu.rgba"
 if (Test-Path $baseline) {if ((Get-FileHash $baseline).Hash -ne $with) {throw "History replay regression: $name"};"$name historyReplayVsPersistentExactRGBA=True"}
 "$name referenceOnVsOffExactRGBA=True"
 Get-Content "logs\vk_persistent_$name.txt" | Select-String 'pixelsDifferent|validationErrors'
 Get-Content "logs\vk_persistent_nocpu_$name.txt" | Select-String 'cpuFrame=|gpuFrame=|cpuOriginal|validationErrors'
}
