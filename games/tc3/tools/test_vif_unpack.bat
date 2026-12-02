@echo off
setlocal
cd /d "%~dp0.."
python -I tools\test_vif_unpack.py
if errorlevel 1 exit /b 1
call "E:\Programs\VisualStudio\VC\Auxiliary\Build\vcvars64.bat" >nul
clang-cl /nologo /std:c++20 /O2 /EHsc /MD /Ithird_party\PS2Recomp\ps2xRuntime\include out\vulkan_test\vif_unpack_differential.cpp /Fo:out\vulkan_test\vif_unpack_differential.obj /Fe:out\vulkan_test\vif_unpack_differential.exe
if errorlevel 1 exit /b 1
out\vulkan_test\vif_unpack_differential.exe
