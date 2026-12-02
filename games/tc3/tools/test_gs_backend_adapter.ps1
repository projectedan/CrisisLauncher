$env:VK_LAYER_PATH='E:\Download\Porting\tools\VulkanSDK\1.4.363.1\Bin'
$env:VK_LOADER_LAYERS_DISABLE='~implicit~'
foreach($case in @(@('demo0','gs_capture_defclear.bin',0),@('demo1','gs_capture_defclear.bin',1),@('demo2','gs_capture_defclear.bin',2),@('title','gs_capture_title2.bin',0),@('movie1','gs_capture_movie.bin',1),@('movie3','gs_capture_movie.bin',3))) {
 $name=$case[0]
 & out\vulkan_test\gs_backend_adapter_compare.exe "logs\$($case[1])" $case[2] out\vulkan_test "logs\vk_backend_$name" > "logs\vk_backend_$name.txt" 2> "logs\vk_backend_${name}_validation.txt"
 if($LASTEXITCODE){Get-Content "logs\vk_backend_${name}_validation.txt" -Tail 8;exit $LASTEXITCODE}
 if((Get-FileHash "logs\vk_backend_${name}_gpu.rgba").Hash -ne (Get-FileHash "logs\vk_runtime_nocpu_${name}_gpu.rgba").Hash){throw "Native backend interface regression: $name"}
 "$name GSBackendInterfaceExactRGBA=True"
 Get-Content "logs\vk_backend_$name.txt"
}
