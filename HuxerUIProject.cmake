include("${CMAKE_CURRENT_LIST_DIR}/AppName.cmake")

if (HUXERUI_PROJECT_PLAN_OUTPUT)
    get_filename_component(HUXERUI_PROJECT_PLAN_DIRECTORY
            "${HUXERUI_PROJECT_PLAN_OUTPUT}"
            DIRECTORY
    )
    file(MAKE_DIRECTORY "${HUXERUI_PROJECT_PLAN_DIRECTORY}")
    file(CONFIGURE OUTPUT "${HUXERUI_PROJECT_PLAN_OUTPUT}" CONTENT [=[
{
  "schema": 1,
  "kind": "app",
  "name": "@FREEIDE_APP_NAME@",
  "id": "com.xiaoa.freeide",
  "target": "@PROJECT_NAME@"
}
]=] @ONLY)
endif ()

if (HUXERUI_PROJECT_PLAN_ONLY)
    return()
endif ()

set(FREEIDE_APP_ICON "${CMAKE_CURRENT_LIST_DIR}/platform/web/favicon.svg")

if (NOT HUXERUI_LIBRARY_GRAPH_ONLY)
    enable_language(CXX)
    if (WIN32)
        enable_language(RC)
    endif ()
endif ()

set(freeide_sdk_components)
set(freeide_build_shared_sdk OFF)
set(freeide_build_static_sdk ON)
if ((WIN32 OR ((CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_SYSTEM_NAME STREQUAL "Darwin") AND FREEIDE_ENABLE_DESKTOP_PLUGINS))
        AND NOT HUXERUI_LIBRARY_GRAPH_ONLY)
    # HuxerUI's app and library helpers prefer the static target when both exist.
    # Select only shared so the app and plugins use the same HuxerUI instance.
    set(freeide_sdk_components COMPONENTS shared)
    set(freeide_build_shared_sdk ON)
    set(freeide_build_static_sdk OFF)
endif ()
if (FREEIDE_BUILD_TESTS AND NOT HUXERUI_LIBRARY_GRAPH_ONLY)
    if (freeide_build_shared_sdk)
        set(freeide_sdk_components COMPONENTS shared testing)
    else ()
        set(freeide_sdk_components COMPONENTS static testing)
    endif ()
endif ()

if (NOT TARGET HuxerUI::huxerui AND NOT TARGET HuxerUI::huxerui_static)
    set(HUXERUI_HOME "$ENV{HUXERUI_HOME}" CACHE PATH "HuxerUI framework directory")
    if (HUXERUI_HOME AND EXISTS "${HUXERUI_HOME}/CMakeLists.txt"
            AND EXISTS "${HUXERUI_HOME}/include/huxerui/huxerui.h")
        set(HUXERUI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        set(HUXERUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(HUXERUI_BUILD_SHARED ${freeide_build_shared_sdk} CACHE BOOL "" FORCE)
        set(HUXERUI_BUILD_STATIC ${freeide_build_static_sdk} CACHE BOOL "" FORCE)
        add_subdirectory("${HUXERUI_HOME}" "${CMAKE_BINARY_DIR}/huxerui-sdk" EXCLUDE_FROM_ALL)
        get_directory_property(HuxerUI_VERSION DIRECTORY "${HUXERUI_HOME}" DEFINITION PROJECT_VERSION)
    elseif (HUXERUI_HOME)
        find_package(HuxerUI 0.8.0 CONFIG REQUIRED ${freeide_sdk_components}
                PATHS "${HUXERUI_HOME}"
                NO_DEFAULT_PATH
                NO_CMAKE_FIND_ROOT_PATH
        )
    else ()
        find_package(HuxerUI 0.8.0 CONFIG REQUIRED ${freeide_sdk_components})
    endif ()
endif ()

if (HuxerUI_VERSION AND HuxerUI_VERSION VERSION_LESS 0.8.0)
    message(FATAL_ERROR "OmniFile requires HuxerUI SDK 0.8.0 or later")
endif ()

if (freeide_build_shared_sdk)
    if (NOT TARGET HuxerUI::huxerui OR TARGET HuxerUI::huxerui_static)
        message(FATAL_ERROR "OmniFile plugin hosting requires the shared HuxerUI SDK alone")
    endif ()
    get_target_property(freeide_sdk_type HuxerUI::huxerui TYPE)
    if (NOT freeide_sdk_type STREQUAL "SHARED_LIBRARY" OR NOT HuxerUI_VERSION)
        message(FATAL_ERROR "OmniFile plugin hosting requires a versioned shared HuxerUI SDK")
    endif ()
endif ()

if (NOT HUXERUI_LIBRARY_GRAPH_ONLY)
    if (WIN32)
        include("${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/huxerui.cmake" OPTIONAL)
    elseif (APPLE)
        include("${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/huxerui.cmake" OPTIONAL)
    elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux")
        include("${CMAKE_CURRENT_SOURCE_DIR}/platform/linux/huxerui.cmake" OPTIONAL)
    elseif (EMSCRIPTEN)
        include("${CMAKE_CURRENT_SOURCE_DIR}/platform/web/huxerui.cmake" OPTIONAL)
    endif ()
endif ()

function(huxerui_configure_project_app target_name)
    if (NOT TARGET ${target_name})
        message(FATAL_ERROR "huxerui_configure_project_app() target does not exist: ${target_name}")
    endif ()
    if (HUXERUI_LIBRARY_GRAPH_ONLY)
        return()
    endif ()

    target_compile_definitions(${target_name} PRIVATE FREEIDE_APP_NAME="${FREEIDE_APP_NAME}")
    get_target_property(HUXERUI_PROJECT_APP_INSTALL_COMPONENT
            ${target_name}
            HUXERUI_APPLICATION_INSTALL_COMPONENT
    )
    if (NOT HUXERUI_PROJECT_APP_INSTALL_COMPONENT
            OR HUXERUI_PROJECT_APP_INSTALL_COMPONENT MATCHES "-NOTFOUND$")
        message(FATAL_ERROR "HuxerUI application target is missing its install component: ${target_name}")
    endif ()

    if (WIN32)
        target_sources(${target_name} PRIVATE
                "${HUXERUI_WINDOWS_MANIFEST}"
                "${HUXERUI_WINDOWS_RESOURCE}"
        )
    endif ()
    if (WIN32 AND COMMAND huxerui_configure_windows_project_package)
        huxerui_configure_windows_project_package(
                ${target_name}
                "${HUXERUI_PROJECT_APP_INSTALL_COMPONENT}"
        )
    endif ()
    if (APPLE AND HUXERUI_MACOS_INFO_PLIST)
        set_target_properties(${target_name} PROPERTIES
                MACOSX_BUNDLE_INFO_PLIST "${HUXERUI_MACOS_INFO_PLIST}"
                MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
                MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
        )
    endif ()
    if (APPLE AND COMMAND huxerui_configure_macos_project_package)
        huxerui_configure_macos_project_package(
                ${target_name}
                "${HUXERUI_PROJECT_APP_INSTALL_COMPONENT}"
        )
    endif ()
    if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND COMMAND huxerui_configure_linux_project_package)
        huxerui_configure_linux_project_package(
                ${target_name}
                "${HUXERUI_PROJECT_APP_INSTALL_COMPONENT}"
        )
    endif ()
    if (EMSCRIPTEN AND COMMAND huxerui_configure_web_app)
        huxerui_configure_web_app(${target_name})
    endif ()
endfunction()
