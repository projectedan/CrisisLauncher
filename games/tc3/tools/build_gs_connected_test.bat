@echo off
setlocal
for %%I in ("%~dp0..") do set ROOT=%%~fI
set SDK=E:\Download\Porting\tools\VulkanSDK\1.4.363.1
call "E:\Programs\VisualStudio\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not exist "%ROOT%\out\vulkan_test" mkdir "%ROOT%\out\vulkan_test"
pushd "%ROOT%\out\vulkan_test"
set GS=%ROOT%\third_party\PS2Recomp\ps2xRuntime
"%SDK%\Bin\dxc.exe" -Gis -spirv -fspv-target-env=vulkan1.3 -T cs_6_0 -E presentMain "%ROOT%\src\rhi\vulkan\gs_present.hlsl" -Fo gs_present.spv || exit /b 1
"%SDK%\Bin\dxc.exe" -Gis -spirv -fspv-target-env=vulkan1.3 -T cs_6_0 -E csMain "%ROOT%\src\rhi\vulkan\gs_state_test.hlsl" -Fo gs_state_fp32.spv || exit /b 1
"%SDK%\Bin\dxc.exe" -Gis -spirv -fspv-target-env=vulkan1.3 -DGS_FP64_DEPTH=1 -T cs_6_0 -E csMain "%ROOT%\src\rhi\vulkan\gs_state_test.hlsl" -Fo gs_state_fp64.spv || exit /b 1
clang-cl /nologo /std:c++20 /O2 /EHsc /D_CRT_SECURE_NO_WARNINGS /DTC3_GS_REPLAY_TOOLS /I"%SDK%\Include" /I"%GS%\include" "%ROOT%\tools\gs_fullframe_compare.cpp" "%ROOT%\src\rhi\gs_frame_packet.cpp" "%ROOT%\src\rhi\vulkan\gs_runtime_session.cpp" "%ROOT%\src\rhi\vulkan\gs_state_test.cpp" "%GS%\src\lib\gs\gs_cpu_backend.cpp" "%GS%\src\lib\gs\ps2_gs_memory.cpp" /Fe:gs_fullframe_compare.exe /link /LIBPATH:"%SDK%\Lib" vulkan-1.lib user32.lib
if errorlevel 1 exit /b 1
clang-cl /nologo /std:c++20 /O2 /EHsc /D_CRT_SECURE_NO_WARNINGS /I"%SDK%\Include" "%ROOT%\tools\gs_runtime_session_test.cpp" "%ROOT%\src\rhi\gs_frame_packet.cpp" "%ROOT%\src\rhi\vulkan\gs_runtime_session.cpp" /Fe:gs_runtime_session_test.exe /link /LIBPATH:"%SDK%\Lib" vulkan-1.lib user32.lib
if errorlevel 1 exit /b 1
clang-cl /nologo /std:c++20 /O2 /EHsc /D_CRT_SECURE_NO_WARNINGS /I"%SDK%\Include" /I"%GS%\include" "%ROOT%\tools\gs_backend_adapter_compare.cpp" "%ROOT%\src\gs\gs_packet_backend.cpp" "%ROOT%\src\gs\gs_validation_backend.cpp" "%ROOT%\src\rhi\gs_frame_packet.cpp" "%ROOT%\src\rhi\vulkan\gs_runtime_session.cpp" "%GS%\src\lib\gs\gs_cpu_backend.cpp" "%GS%\src\lib\gs\ps2_gs_memory.cpp" /Fe:gs_backend_adapter_compare.exe /link /LIBPATH:"%SDK%\Lib" vulkan-1.lib user32.lib
set RESULT=%ERRORLEVEL%
popd
exit /b %RESULT%
