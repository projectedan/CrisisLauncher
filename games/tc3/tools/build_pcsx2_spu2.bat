@echo off
rem Builds PCSX2 2.8.2's SPU2 core as tc3-pcsx2-spu2.dll (third_party\pcsx2_spu2_bridge; GPL-3) from the Fukami
rem checkout and the PCSX2 source already fetched for the GS bridge, then runs the library's own self-test.
rem Output: %FUKAMI%\build-tc3-pcsx2-spu2\tc3-pcsx2-spu2.dll
setlocal
for %%I in ("%~dp0..") do set ROOT=%%~fI
set FUKAMI=E:\Download\Porting\tools\downloads\fukami
call "E:\Programs\VisualStudio\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set PATH=E:\Programs\VisualStudio\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;E:\Programs\VisualStudio\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%
cmake -S "%ROOT%\third_party\pcsx2_spu2_bridge" -B "%FUKAMI%\build-tc3-pcsx2-spu2" -G Ninja ^
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl ^
  "-DTC3_FUKAMI_DIR=%FUKAMI:\=/%" || exit /b 1
cmake --build "%FUKAMI%\build-tc3-pcsx2-spu2" || exit /b 1
ctest --test-dir "%FUKAMI%\build-tc3-pcsx2-spu2" --output-on-failure || exit /b 1
echo == done: %FUKAMI%\build-tc3-pcsx2-spu2\tc3-pcsx2-spu2.dll
