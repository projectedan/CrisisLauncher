@echo off
rem Builds PS2Recomp's recompiler and analyzer (not the runtime) into out\tools.
setlocal
set ROOT=%~dp0..
call "E:\Programs\VisualStudio\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set PATH=E:\Programs\VisualStudio\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;E:\Programs\VisualStudio\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%
cmake -S "%ROOT%\third_party\PS2Recomp" -B "%ROOT%\out\tools" -G Ninja ^
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl ^
  -DPS2X_BUILD_RECOMP=ON -DPS2X_BUILD_ANALYZER=ON -DPS2X_BUILD_RUNTIME=OFF ^
  -DPS2X_BUILD_TEST=OFF -DPS2X_BUILD_STUDIO=OFF || exit /b 1
cmake --build "%ROOT%\out\tools" || exit /b 1
