cmake_minimum_required(VERSION 3.24)
project(OmniFileMaterialIconPlugin VERSION 1.0.0 LANGUAGES CXX)

set(HUXERUI_HOME "$ENV{HUXERUI_HOME}" CACHE PATH "HuxerUI SDK directory")
if (WIN32 AND MSVC AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
    find_package(HuxerUI CONFIG REQUIRED COMPONENTS shared HINTS "${HUXERUI_HOME}")
else ()
    message(FATAL_ERROR "This OmniFile plugin package requires Windows x64 with the MSVC ABI")
endif ()

set(FREEIDE_PLUGIN_SDK "" CACHE PATH "OmniFile plugin SDK directory for the selected build configuration")
if (NOT EXISTS "${FREEIDE_PLUGIN_SDK}/PluginKit.cmake"
        OR NOT EXISTS "${FREEIDE_PLUGIN_SDK}/freeide_icon_theme.h"
        OR NOT EXISTS "${FREEIDE_PLUGIN_SDK}/cpp-abi.txt")
    message(FATAL_ERROR "Set FREEIDE_PLUGIN_SDK to the output of OmniFile-plugin-sdk with freeide_icon_theme.h")
endif ()
include("${FREEIDE_PLUGIN_SDK}/PluginKit.cmake")

# Keep originals in the source tree. Bundle PNG bytes into one raw resource to avoid
# thousands of file opens during package inspection, installation, and activation.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
file(GLOB icon_inputs CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/resources/raw/icons/*.png")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    ${icon_inputs} resources/raw/icon-theme.map resources/raw/upstream.json
    resources/raw/LICENSE resources/raw/LICENSE-Lib-PluginKit.txt pack_icons.py)
set(packed_resources "${CMAKE_CURRENT_BINARY_DIR}/packed-resources")
execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/pack_icons.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/raw" "${packed_resources}/raw"
    COMMAND_ERROR_IS_FATAL ANY)

add_library(freeide-material-icon MODULE material_icon.cpp icon_map.cpp)
hpk_add_plugin(freeide-material-icon MANIFEST plugin.json.in
    RESOURCE_ROOT "${packed_resources}" RESOURCE_NAMESPACE freeide_material_icon)
file(READ "${FREEIDE_PLUGIN_SDK}/cpp-abi.txt" freeide_plugin_abi)
target_compile_definitions(freeide-material-icon PRIVATE "FREEIDE_EXPECTED_PLUGIN_ABI=\"${freeide_plugin_abi}\"")
