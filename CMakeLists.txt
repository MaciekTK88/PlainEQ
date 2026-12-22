cmake_minimum_required(VERSION 3.20)
project(PlainEQ VERSION 1.2.0 LANGUAGES CXX RC)

if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "PlainEQ is built with MSVC for 64-bit Windows.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")  # nothing to redistribute
add_compile_options(/W4 /permissive- /utf-8 /GS /guard:cf "$<$<CONFIG:Release>:/O2;/Gy;/Gw>")
add_link_options(/guard:cf /DYNAMICBASE /NXCOMPAT "$<$<CONFIG:Release>:/OPT:REF;/OPT:ICF>")
add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00 PLAINEQ_VERSION="${PROJECT_VERSION}")

add_library(core STATIC src/core/preset.cpp src/core/preset.h src/core/eq.h src/core/live.h src/core/spectrum.h)
target_link_libraries(core PUBLIC shell32 ole32)

enable_testing()
add_executable(dsp_tests tests/dsp_tests.cpp tests/check.h)
target_link_libraries(dsp_tests core)
foreach(group flat design curve gain smooth channels presets spectrum speed)
  add_test(NAME dsp_${group} COMMAND dsp_tests ${group})
endforeach()

# The effect that runs inside the Windows audio engine
add_library(PlainEqApo SHARED src/apo/apo.cpp src/apo/apo.def src/apo/ids.h)
target_link_libraries(PlainEqApo core AudioBaseProcessingObjectV140 audioeng audiomediatypecrt uuid user32 advapi32)

add_executable(apo_tests tests/apo_tests.cpp tests/check.h)
target_link_libraries(apo_tests core audiomediatypecrt propsys uuid user32)
add_test(NAME apo COMMAND apo_tests $<TARGET_FILE:PlainEqApo> ${CMAKE_BINARY_DIR}/apo-test-data)

add_library(ui STATIC src/ui/view.cpp src/ui/view.h src/ui/gfx.h)
target_link_libraries(ui PUBLIC core d2d1 dwrite comctl32 user32 gdi32 advapi32)

add_library(setup STATIC src/app/setup.cpp src/app/setup.h src/app/resource.h)
target_link_libraries(setup PUBLIC core advapi32 ole32 shell32 shlwapi user32 uuid)

add_executable(setup_tests tests/setup_tests.cpp tests/check.h)
target_link_libraries(setup_tests setup)
add_test(NAME setup COMMAND setup_tests)

# The plugin for DAWs
add_library(PlainEqVst3 SHARED src/vst3/plugin.cpp src/vst3/plugin.def src/vst3/vst3.h)
set_target_properties(PlainEqVst3 PROPERTIES OUTPUT_NAME PlainEQ SUFFIX .vst3)
target_link_libraries(PlainEqVst3 ui)

# The program; carries the effect and the plugin inside, so one file is all there is to distribute
file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/$<CONFIG>/app.rc CONTENT "#include <windows.h>
#include \"${CMAKE_SOURCE_DIR}/src/app/resource.h\"
#pragma code_page(65001)
CREATEPROCESS_MANIFEST_RESOURCE_ID RT_MANIFEST \"${CMAKE_SOURCE_DIR}/src/app/app.manifest\"
IDI_APP ICON \"${CMAKE_SOURCE_DIR}/src/app/app.ico\"
IDR_EFFECT RCDATA \"$<TARGET_FILE:PlainEqApo>\"
IDR_PLUGIN RCDATA \"$<TARGET_FILE:PlainEqVst3>\"
IDR_PRESET RCDATA \"${CMAKE_SOURCE_DIR}/presets/Sennheiser HD490 Pro (Mixing Pads).txt\"
VS_VERSION_INFO VERSIONINFO FILEVERSION ${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${PROJECT_VERSION_PATCH},0 PRODUCTVERSION ${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${PROJECT_VERSION_PATCH},0 FILEOS VOS_NT_WINDOWS32 FILETYPE VFT_APP
BEGIN BLOCK \"StringFileInfo\" BEGIN BLOCK \"040904b0\" BEGIN
VALUE \"FileDescription\", \"PlainEQ\" VALUE \"ProductName\", \"PlainEQ\" VALUE \"FileVersion\", \"${PROJECT_VERSION}\" VALUE \"ProductVersion\", \"${PROJECT_VERSION}\" VALUE \"OriginalFilename\", \"PlainEQ.exe\"
END END BLOCK \"VarFileInfo\" BEGIN VALUE \"Translation\", 0x409, 1200 END END
")
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/$<CONFIG>/app.res
  COMMAND ${CMAKE_RC_COMPILER} /nologo /fo ${CMAKE_BINARY_DIR}/$<CONFIG>/app.res ${CMAKE_BINARY_DIR}/$<CONFIG>/app.rc
  DEPENDS PlainEqApo PlainEqVst3 $<TARGET_FILE:PlainEqApo> $<TARGET_FILE:PlainEqVst3> ${CMAKE_BINARY_DIR}/$<CONFIG>/app.rc
          src/app/app.manifest src/app/app.ico src/app/resource.h "presets/Sennheiser HD490 Pro (Mixing Pads).txt"
  VERBATIM)
add_library(route STATIC src/app/route.cpp src/app/route.h src/app/devices.cpp src/app/devices.h src/core/bridge.h)
target_link_libraries(route PUBLIC core avrt advapi32 ole32 uuid)
add_executable(PlainEQ WIN32 src/app/main.cpp src/app/setup_view.cpp src/app/setup_view.h ${CMAKE_BINARY_DIR}/$<CONFIG>/app.res)
target_link_libraries(PlainEQ setup ui route dwmapi)
target_link_options(PlainEQ PRIVATE /MANIFEST:NO ${CMAKE_BINARY_DIR}/$<CONFIG>/app.res)
set_target_properties(PlainEQ PROPERTIES LINK_DEPENDS ${CMAKE_BINARY_DIR}/$<CONFIG>/app.res)

add_executable(vst3_tests tests/vst3_tests.cpp tests/check.h src/vst3/vst3.h)
target_link_libraries(vst3_tests core user32 gdi32)
add_test(NAME vst3 COMMAND vst3_tests $<TARGET_FILE:PlainEqVst3>)

add_executable(route_tests tests/route_tests.cpp tests/check.h src/core/bridge.h)
foreach(rate 44100 48000 96000)
  add_test(NAME route_${rate} COMMAND route_tests ${rate})
endforeach()
add_test(NAME route_hour_slower COMMAND route_tests -7.3 0)
add_test(NAME route_hour_slower_known COMMAND route_tests -7.3 -0.35)
add_test(NAME route_hour_faster COMMAND route_tests 7.3 0)
add_test(NAME route_hour_far COMMAND route_tests -20 0)
add_test(NAME route_hour_jumps_slower COMMAND route_tests -7.3 0 jumps)
add_test(NAME route_hour_jumps_faster COMMAND route_tests 7.3 0 jumps)

add_executable(route_device_test tests/route_device_test.cpp tests/check.h)
target_link_libraries(route_device_test route)
