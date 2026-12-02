@echo off
setlocal
cd /d "%~dp0.."
call "E:\Programs\VisualStudio\VC\Auxiliary\Build\vcvars64.bat" >nul
clang-cl /nologo /std:c++20 /O2 /EHsc /MD /Ithird_party\PS2Recomp\ps2xIOP\src /Ithird_party\PS2Recomp\ps2xIOP\include tools\test_iop_idle.cpp /Fo:out\vulkan_test\test_iop_idle.obj /Fe:out\vulkan_test\test_iop_idle.exe /link out\game\ps2xIOP\ps2_iop.lib
if errorlevel 1 exit /b 1
set TC3_IOP_SINGLE_SCAN=1
set TC3_IOP_VERIFY=1
set TC3_IOP_IDLE_CACHE=0
out\vulkan_test\test_iop_idle.exe
if errorlevel 1 exit /b 1
set TC3_IOP_IDLE_CACHE=1
out\vulkan_test\test_iop_idle.exe

