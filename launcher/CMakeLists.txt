cmake_minimum_required(VERSION 3.20)
project(CrisisLauncher CXX C RC)

# One exe with no runtime DLLs of its own: the C runtime is linked in.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# raylib from a local source folder (nothing is downloaded): -DRAYLIB_DIR=<folder>
set(RAYLIB_DIR "" CACHE PATH "raylib's source folder")
if(NOT EXISTS "${RAYLIB_DIR}/CMakeLists.txt")
  message(FATAL_ERROR "Set RAYLIB_DIR to raylib's source folder")
endif()
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
add_subdirectory("${RAYLIB_DIR}" raylib EXCLUDE_FROM_ALL)

# The launcher's version: the file VERSION, also read by tools\package.ps1 for the package's name
file(STRINGS "${CMAKE_SOURCE_DIR}/VERSION" LAUNCHER_VERSION LIMIT_COUNT 1)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/VERSION")

add_executable(CrisisLauncher src/main.cpp src/proc.cpp src/pad.cpp src/disc.cpp src/steam.cpp src/save.cpp src/update.cpp assets/launcher.rc)
target_compile_definitions(CrisisLauncher PRIVATE LAUNCHER_VERSION="${LAUNCHER_VERSION}")
# the icon file is named inside the .rc, where the build does not look: without this a new icon was not built in
# (2026-11-30: the exe kept the old one)
set_source_files_properties(assets/launcher.rc PROPERTIES OBJECT_DEPENDS "${CMAKE_SOURCE_DIR}/assets/launcher.ico")
target_link_libraries(CrisisLauncher PRIVATE raylib comdlg32 shell32 ole32 uuid advapi32 winhttp bcrypt)
if(MSVC)
  # a window program (no console), entered through main()
  target_link_options(CrisisLauncher PRIVATE /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup)
endif()
add_custom_command(TARGET CrisisLauncher POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/assets" "$<TARGET_FILE_DIR:CrisisLauncher>/assets")
