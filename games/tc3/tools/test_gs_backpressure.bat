@echo off
setlocal
cd /d "%~dp0.."
call "E:\Programs\VisualStudio\VC\Auxiliary\Build\vcvars64.bat" >nul
set SDK=E:\Download\Porting\tools\VulkanSDK\1.4.363.1
set GS=third_party\PS2Recomp\ps2xRuntime
pushd out\vulkan_test
clang-cl /nologo /std:c++20 /O2 /EHsc /MD /D_CRT_SECURE_NO_WARNINGS /DTC3_GS_REPLAY_TOOLS /I"%SDK%\Include" /I"..\..\%GS%\include" ..\..\tools\test_gs_backpressure.cpp ..\..\src\gs\gs_packet_backend.cpp ..\..\src\gs\gs_validation_backend.cpp ..\..\src\rhi\gs_frame_packet.cpp ..\..\src\rhi\vulkan\gs_runtime_session.cpp "..\..\%GS%\src\lib\gs\gs_cpu_backend.cpp" "..\..\%GS%\src\lib\gs\ps2_gs_memory.cpp" /Fe:test_gs_backpressure.exe /link /LIBPATH:"%SDK%\Lib" vulkan-1.lib user32.lib
if errorlevel 1 (popd & exit /b 1)
test_gs_backpressure.exe
set RESULT=%ERRORLEVEL%
popd
exit /b %RESULT%
