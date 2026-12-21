if (CMAKE_VERSION VERSION_LESS 3.24)
    message(FATAL_ERROR "OmniFile's plugin integration requires CMake 3.24 or later")
endif ()

include(FetchContent)
FetchContent_Declare(freeide_pluginkit
    GIT_REPOSITORY https://github.com/HuxerUI/Lib-PluginKit.git
    GIT_TAG 973979548154ceeb0459d168f1da944f171eadf5
)
# The SDK CLI configures the Android library graph and Gradle configures the NDK
# build separately. Allow both to use the same offline checkout.
set(FETCHCONTENT_SOURCE_DIR_FREEIDE_PLUGINKIT "$ENV{FETCHCONTENT_SOURCE_DIR_FREEIDE_PLUGINKIT}"
    CACHE PATH "Local checkout of the pinned Lib-PluginKit revision")
set(HPK_ARCHIVE_SOURCE_DIR "$ENV{HPK_ARCHIVE_SOURCE_DIR}" CACHE PATH
    "Local checkout of PluginKit's pinned Lib-Archive dependency")
set(HPK_BUILD_GENERATOR OFF CACHE BOOL "Build the PluginKit contract generator" FORCE)
set(HPK_USE_PREBUILT_HOST_TOOL ON CACHE BOOL "Use PluginKit's native prebuilt hpk")
FetchContent_MakeAvailable(freeide_pluginkit)
# Register the Android Java module in HuxerUI's library graph. The Gradle shell
# includes that module along with the Java halves of the other HuxerUI libraries.
if (ANDROID OR HUXERUI_LIBRARY_GRAPH_ONLY)
    huxerui_use_library(OmniFile TARGET HuxerUI::PluginKit)
endif ()
if (HUXERUI_LIBRARY_GRAPH_ONLY)
    return()
endif ()

if (ANDROID)
    hpk_use_runtime(OmniFile)
    # OmniFile publishes only handwritten contracts. Compile upstream's ABI probe
    # with the NDK and extract its stamp without building or running native hpk.
    add_executable(hpk-abi-stamp EXCLUDE_FROM_ALL "${freeide_pluginkit_SOURCE_DIR}/src/abi_stamp.cpp")
    target_link_libraries(hpk-abi-stamp PRIVATE HuxerUI::PluginKit)
    _hpk_set_abi(hpk-abi-stamp)
else ()
    # The desktop project also defines a worker and developer tools.
    set_property(DIRECTORY "${freeide_pluginkit_SOURCE_DIR}" PROPERTY EXCLUDE_FROM_ALL TRUE)
    target_link_libraries(OmniFile PRIVATE HuxerUI::PluginKit)
endif ()
if (CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND MSVC
        AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 19
        AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 20)
    # clang-cl 19 crashes during optimization of PluginKit's upgrade coroutine.
    set_property(SOURCE "${freeide_pluginkit_SOURCE_DIR}/src/manager.cpp"
        TARGET_DIRECTORY huxerui_pluginkit APPEND PROPERTY COMPILE_OPTIONS /Od)
endif ()

_hpk_package_target(freeide_plugin_target)
_hpk_set_abi(OmniFile)
target_compile_definitions(OmniFile PRIVATE FREEIDE_HAS_PLUGINKIT=1
    FREEIDE_PLUGIN_TARGET="${freeide_plugin_target}")
target_include_directories(OmniFile PRIVATE "${CMAKE_CURRENT_LIST_DIR}")

set(pluginkit_license "${freeide_pluginkit_SOURCE_DIR}/LICENSE")
if (WIN32)
    add_custom_command(TARGET OmniFile POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:HuxerUI::huxerui>" "$<TARGET_FILE_DIR:OmniFile>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${pluginkit_license}"
            "$<TARGET_FILE_DIR:OmniFile>/LICENSE-Lib-PluginKit.txt"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${freeide_pluginkit_SOURCE_DIR}/prebuilt/hpk/THIRD_PARTY_NOTICES.txt"
            "$<TARGET_FILE_DIR:OmniFile>/THIRD_PARTY_NOTICES-PluginKit.txt"
        VERBATIM)
    if (HUXERUI_PACKAGE)
        get_target_property(app_install_component OmniFile HUXERUI_APPLICATION_INSTALL_COMPONENT)
        install(FILES "${pluginkit_license}" DESTINATION . RENAME LICENSE-Lib-PluginKit.txt
            COMPONENT "${app_install_component}")
        install(FILES "${freeide_pluginkit_SOURCE_DIR}/prebuilt/hpk/THIRD_PARTY_NOTICES.txt"
            DESTINATION . RENAME THIRD_PARTY_NOTICES-PluginKit.txt COMPONENT "${app_install_component}")
    endif ()
endif ()

# The SDK carries public contracts, the target ABI stamp, and upstream's native
# bundler. Extract a cross-compiled ABI from the target binary so its compiler
# determines the stamp without running the target executable.
set(sdk_directory "${CMAKE_CURRENT_BINARY_DIR}/plugin-sdk/OmniFile/$<CONFIG>")
if (CMAKE_CROSSCOMPILING)
    set(stamp_script "${CMAKE_CURRENT_LIST_DIR}/ReadPluginKitAbi.cmake")
    set(stamp_command "${CMAKE_COMMAND}" "-DABI_BINARY=$<TARGET_FILE:hpk-abi-stamp>"
        "-DABI_OUTPUT=${sdk_directory}/cpp-abi.txt" "-DABI_ANDROID=${ANDROID}" -P "${stamp_script}")
    set(stamp_inputs "${stamp_script}")
else ()
    set(stamp_command "$<TARGET_FILE:hpk-abi-stamp>" "${sdk_directory}/cpp-abi.txt")
endif ()
add_custom_command(OUTPUT "${sdk_directory}/cpp-abi.txt"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${sdk_directory}"
    COMMAND ${stamp_command}
    DEPENDS hpk-abi-stamp ${stamp_inputs}
    VERBATIM)
if (ANDROID)
    set(runtime_sdk_commands
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${sdk_directory}/runtime/${ANDROID_ABI}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:hpk_runtime>"
            "${sdk_directory}/runtime/${ANDROID_ABI}/libhpk_runtime.so"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${freeide_pluginkit_SOURCE_DIR}/cmake/PluginKitAndroid.cmake"
            "${sdk_directory}/PluginKitAndroid.cmake")
endif ()
# Export a tool for the SDK's consumer platform, never the build machine's hpk
# when cross-compiling (for example Linux -> Windows).
if (ANDROID)
    _hpk_host_target(sdk_tool_platform)
else ()
    set(sdk_tool_platform "${freeide_plugin_target}")
endif ()
set(sdk_tool_name hpk)
if (sdk_tool_platform STREQUAL "windows-x86_64-msvc")
    set(sdk_tool_name hpk.exe)
endif ()
set(sdk_tool_directory "${freeide_pluginkit_SOURCE_DIR}/prebuilt/hpk/${sdk_tool_platform}")
if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CROSSCOMPILING AND NOT HPK_USE_PREBUILT_HOST_TOOL)
    # Native offline builds can publish PluginKit's own source-built bundler.
    _hpk_source_fingerprint("${freeide_pluginkit_SOURCE_DIR}" tool_fingerprint tool_inputs)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${tool_inputs})
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/hpk.sources" "${tool_fingerprint}\n")
    set(sdk_tool_files "$<TARGET_FILE:hpk>" "${CMAKE_CURRENT_BINARY_DIR}/hpk.sources")
else ()
    foreach (tool_file IN ITEMS "${sdk_tool_name}" hpk.sources)
        if (NOT EXISTS "${sdk_tool_directory}/${tool_file}")
            message(FATAL_ERROR "Pinned PluginKit is missing the ${sdk_tool_platform} prebuilt ${tool_file}")
        endif ()
    endforeach ()
    set(sdk_tool_files "${sdk_tool_directory}/${sdk_tool_name}" "${sdk_tool_directory}/hpk.sources")
endif ()
add_custom_target(OmniFile-plugin-sdk
    ${runtime_sdk_commands}
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        ${sdk_tool_files}
        "${sdk_directory}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${freeide_pluginkit_SOURCE_DIR}/prebuilt/hpk/THIRD_PARTY_NOTICES.txt"
        "${sdk_directory}/THIRD_PARTY_NOTICES-hpk.txt"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${freeide_pluginkit_SOURCE_DIR}/include/huxerui"
        "${sdk_directory}/huxerui"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${freeide_pluginkit_SOURCE_DIR}/cmake/PluginKit.cmake"
        "${freeide_pluginkit_SOURCE_DIR}/cmake/PluginKitHostTool.cmake"
        "${CMAKE_CURRENT_LIST_DIR}/freeide_contract_identity.h"
        "${CMAKE_CURRENT_LIST_DIR}/freeide_command.h"
        "${CMAKE_CURRENT_LIST_DIR}/freeide_top_bar.h"
        "${CMAKE_CURRENT_LIST_DIR}/freeide_editor.h"
        "${CMAKE_CURRENT_LIST_DIR}/freeide_editor_provider.h"
        "${CMAKE_CURRENT_LIST_DIR}/freeide_preview_actions.h"
        "${CMAKE_CURRENT_LIST_DIR}/freeide_status_bar.h"
        "${CMAKE_CURRENT_LIST_DIR}/freeide_settings_page.h"
        "${CMAKE_CURRENT_LIST_DIR}/freeide_settings_ui.h"
        "${CMAKE_CURRENT_LIST_DIR}/../docs/settings-ui.md"
        "${CMAKE_CURRENT_LIST_DIR}/freeide_file_handler.h"
        "${CMAKE_CURRENT_LIST_DIR}/freeide_icon_theme.h"
        "${CMAKE_CURRENT_LIST_DIR}/freeide_theme.h"
        "${CMAKE_CURRENT_LIST_DIR}/freeide_i18n.h"
        "${CMAKE_CURRENT_LIST_DIR}/freeide_side_panel.h"
        "${CMAKE_CURRENT_LIST_DIR}/freeide_tool_window.h"
        "${CMAKE_CURRENT_LIST_DIR}/freeide_tool_focus.h"
        "${CMAKE_CURRENT_LIST_DIR}/freeide_terminal_preferences.h"
        "${CMAKE_CURRENT_LIST_DIR}/freeide_project.h"
        "${sdk_directory}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${pluginkit_license}"
        "${sdk_directory}/LICENSE-Lib-PluginKit.txt"
    DEPENDS "${sdk_directory}/cpp-abi.txt"
    VERBATIM)
