@echo off
rem Builds PS2Recomp's recompiler and analyzer (not the runtime) into out\tools.
rem Their libraries (elfio, toml11, fmt, libdwarf, rabbitizer, nlohmann_json) come from the shared folder below, as
rem fetched for Time Crisis 3: nothing is downloaded.
setlocal
set ROOT=%~dp0..
set DEPS=E:/Download/Porting/tools/ps2deps
if not exist "%DEPS%\fmt-src\CMakeLists.txt" (echo Shared libraries missing in %DEPS% & exit /b 1)
call "E:\Programs\VisualStudio\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set PATH=E:\Programs\VisualStudio\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;E:\Programs\VisualStudio\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%
cmake -S "%ROOT%\third_party\PS2Recomp" -B "%ROOT%\out\tools" -G Ninja ^
  -DFETCHCONTENT_FULLY_DISCONNECTED=ON ^
  "-DFETCHCONTENT_SOURCE_DIR_ELFIO=%DEPS%/elfio-src" "-DFETCHCONTENT_SOURCE_DIR_TOML11=%DEPS%/toml11-src" ^
  "-DFETCHCONTENT_SOURCE_DIR_FMT=%DEPS%/fmt-src" "-DFETCHCONTENT_SOURCE_DIR_LIBDWARF=%DEPS%/libdwarf-src" ^
  "-DFETCHCONTENT_SOURCE_DIR_RABBITIZER=%DEPS%/rabbitizer-src" "-DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON=%DEPS%/nlohmann_json-src" ^
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl ^
  -DPS2X_BUILD_RECOMP=ON -DPS2X_BUILD_ANALYZER=ON -DPS2X_BUILD_RUNTIME=OFF ^
  -DPS2X_BUILD_TEST=OFF -DPS2X_BUILD_STUDIO=OFF || exit /b 1
cmake --build "%ROOT%\out\tools" || exit /b 1
