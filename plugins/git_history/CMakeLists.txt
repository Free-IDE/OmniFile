cmake_minimum_required(VERSION 3.24)
project(OmniFileGitHistory VERSION 0.2.0 LANGUAGES C CXX)

include(FetchContent)
# libgit2 declares an older policy baseline. Keep the options below effective.
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
set(BUILD_SHARED_LIBS OFF)
set(BUILD_TESTS OFF)
set(BUILD_CLI OFF)
set(USE_SSH OFF CACHE STRING "SSH backend")
set(USE_HTTPS OFF CACHE STRING "HTTPS backend")
set(USE_NTLMCLIENT OFF CACHE BOOL "NTLM support")
set(USE_BUNDLED_ZLIB ON)
set(STATIC_CRT OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
FetchContent_Declare(git2
    URL https://codeload.github.com/libgit2/libgit2/tar.gz/refs/tags/v1.9.2
    URL_HASH SHA256=6f097c82fc06ece4f40539fb17e9d41baf1a5a2fc26b1b8562d21b89bc355fe6
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(git2)

option(FREEIDE_GIT_HISTORY_TESTS "Build the Git history backend tests" OFF)
if (FREEIDE_GIT_HISTORY_TESTS)
    enable_testing()
    add_executable(git_history_tests tests.cpp git_history.cpp)
    target_compile_features(git_history_tests PRIVATE cxx_std_20)
    target_include_directories(git_history_tests PRIVATE "${git2_SOURCE_DIR}/include")
    target_link_libraries(git_history_tests PRIVATE libgit2package)
    add_test(NAME git_history.backend COMMAND git_history_tests)
endif ()

option(FREEIDE_GIT_HISTORY_PLUGIN "Build the OmniFile native plugin package" ON)
if (NOT FREEIDE_GIT_HISTORY_PLUGIN)
    return()
endif ()

set(HUXERUI_HOME "$ENV{HUXERUI_HOME}" CACHE PATH "HuxerUI SDK directory")
if (WIN32 AND MSVC AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
    find_package(HuxerUI CONFIG REQUIRED COMPONENTS shared HINTS "${HUXERUI_HOME}")
else ()
    message(FATAL_ERROR "The OmniFile Git History plugin requires Windows x64 with the MSVC ABI")
endif ()

set(FREEIDE_PLUGIN_SDK "" CACHE PATH "OmniFile plugin SDK directory for the selected build configuration")
foreach (sdk_file IN ITEMS PluginKit.cmake freeide_side_panel.h freeide_project.h cpp-abi.txt LICENSE-Lib-PluginKit.txt PluginKitHostTool.cmake)
    if (NOT EXISTS "${FREEIDE_PLUGIN_SDK}/${sdk_file}")
        message(FATAL_ERROR "Set FREEIDE_PLUGIN_SDK to the output of OmniFile-plugin-sdk with ${sdk_file}")
    endif ()
endforeach ()
include("${FREEIDE_PLUGIN_SDK}/PluginKit.cmake")

add_library(freeide-git-history MODULE panel.cpp repository_source.cpp git_history.cpp)
if (MSVC)
    target_compile_options(freeide-git-history PRIVATE /utf-8)
endif ()
target_include_directories(freeide-git-history PRIVATE "${git2_SOURCE_DIR}/include")
target_link_libraries(freeide-git-history PRIVATE libgit2package)
hpk_add_plugin(freeide-git-history MANIFEST plugin.json.in)
file(READ "${FREEIDE_PLUGIN_SDK}/cpp-abi.txt" freeide_plugin_abi)
string(STRIP "${freeide_plugin_abi}" freeide_plugin_abi)
target_compile_definitions(freeide-git-history PRIVATE "FREEIDE_EXPECTED_PLUGIN_ABI=\"${freeide_plugin_abi}\"")

get_target_property(package_directory freeide-git-history HPK_PACKAGE_DIRECTORY)
add_custom_target(freeide-git-history-notices
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${package_directory}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${FREEIDE_PLUGIN_SDK}/LICENSE-Lib-PluginKit.txt"
        "${package_directory}/LICENSE-Lib-PluginKit.txt"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${git2_SOURCE_DIR}/COPYING" "${package_directory}/LICENSE.txt"
    VERBATIM)
add_dependencies(freeide-git-history-package freeide-git-history-notices)
