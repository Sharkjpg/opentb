cmake_minimum_required(VERSION 3.20)

project(opentb VERSION 1.0.0 LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Static CRT: /MT (Release) and /MTd (Debug). No VC++ redistributable needed.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_executable(opentb WIN32
  src/main.cpp
  src/config.cpp
  src/taskbar_manager.cpp
  src/window_monitor.cpp
  src/tray_ui.cpp
  src/xaml_bridge.cpp
  res/opentb.rc
)

target_compile_definitions(opentb PRIVATE
  UNICODE _UNICODE
  WIN32_LEAN_AND_MEAN NOMINMAX
  _WIN32_WINNT=0x0A00 WINVER=0x0A00 NTDDI_VERSION=0x0A000000
)

# All system DLLs that ship with every Windows 10/11 install.
target_link_libraries(opentb PRIVATE user32 shell32 advapi32 dwmapi)

set(OPENTB_OPTIMIZED "$<OR:$<CONFIG:Release>,$<CONFIG:MinSizeRel>,$<CONFIG:RelWithDebInfo>>")

if(MSVC)
  # MSVC or clang-cl
  target_compile_options(opentb PRIVATE
    /W4 /permissive- /utf-8 /EHsc /GR- /Zc:__cplusplus
    $<${OPENTB_OPTIMIZED}:/O2 /GL /Gy /Gw>
  )
  target_link_options(opentb PRIVATE
    /MANIFEST:NO          # the manifest is embedded through res/opentb.rc
    $<${OPENTB_OPTIMIZED}:/LTCG /OPT:REF /OPT:ICF /INCREMENTAL:NO>
  )
else()
  # MinGW-w64 (GCC or Clang)
  target_compile_options(opentb PRIVATE
    -Wall -Wextra -Wpedantic -fno-rtti
    $<${OPENTB_OPTIMIZED}:-O2 -flto -ffunction-sections -fdata-sections>
  )
  target_link_options(opentb PRIVATE
    -municode -static
    $<${OPENTB_OPTIMIZED}:-flto -s -Wl,--gc-sections>
  )
endif()

# ---------------------------------------------------------------------------
# opentb_xaml.dll: the opt-in Windows 11 22H2+ helper loaded into Explorer by
# the XAML Diagnostics API. It needs the Windows SDK's xamlom.h and WinRT
# headers, so it is built with MSVC only. opentb.exe works without it; the
# Windows 11 XAML mode is then simply unavailable.
if(MSVC)
  add_library(opentb_xaml SHARED
    xaml/opentb_xaml.cpp
    xaml/opentb_xaml.def
  )
  target_compile_definitions(opentb_xaml PRIVATE
    UNICODE _UNICODE
    WIN32_LEAN_AND_MEAN NOMINMAX
    _WIN32_WINNT=0x0A00 WINVER=0x0A00 NTDDI_VERSION=0x0A000000
  )
  target_link_libraries(opentb_xaml PRIVATE user32 ole32)
  target_compile_options(opentb_xaml PRIVATE
    /W4 /permissive- /utf-8 /EHsc /GR- /Zc:__cplusplus
    $<${OPENTB_OPTIMIZED}:/O2 /GL /Gy /Gw>
  )
  target_link_options(opentb_xaml PRIVATE
    $<${OPENTB_OPTIMIZED}:/LTCG /OPT:REF /OPT:ICF /INCREMENTAL:NO>
  )
  # Both targets land in the same output folder (build/Release with Visual
  # Studio generators), so the DLL already sits next to opentb.exe.
endif()
