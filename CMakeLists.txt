cmake_minimum_required(VERSION 3.24)

# CMake initializes Apple deployment defaults during the first project() call.
# Explicit settings and toolchains retain ownership of their target platform.
if (CMAKE_HOST_APPLE AND (NOT CMAKE_SYSTEM_NAME OR CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        AND NOT CMAKE_TOOLCHAIN_FILE AND "$ENV{CMAKE_TOOLCHAIN_FILE}" STREQUAL ""
        AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET AND "$ENV{MACOSX_DEPLOYMENT_TARGET}" STREQUAL "")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "Minimum macOS deployment target")
endif ()

project(OmniFile VERSION 0.2.0 LANGUAGES NONE)

option(FREEIDE_BUILD_TESTS "Build OmniFile C++ tests" OFF)
# Linux desktop hosting is opt-in until its SDK/ABI is published for plugins.
set(freeide_desktop_plugins_default OFF)
if ("$ENV{FREEIDE_PACKAGE_PLUGINS}" STREQUAL "ON")
    set(freeide_desktop_plugins_default ON)
endif ()
option(FREEIDE_ENABLE_DESKTOP_PLUGINS "Enable Linux and macOS desktop plugin hosting" ${freeide_desktop_plugins_default})
option(FREEIDE_ENABLE_WEBVIEW "Provide the native desktop browser for preview plugins" ${freeide_desktop_plugins_default})
include("${CMAKE_CURRENT_SOURCE_DIR}/HuxerUIProject.cmake")
if (HUXERUI_PROJECT_PLAN_ONLY)
    return()
endif ()

if (MSVC)
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:/utf-8>)
endif ()

file(GLOB_RECURSE APP_SOURCE_FILES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cc"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cxx"
)
if (NOT HUXERUI_LIBRARY_GRAPH_ONLY)
    if (APPLE)
        enable_language(OBJCXX)
        list(APPEND APP_SOURCE_FILES "${CMAKE_CURRENT_SOURCE_DIR}/src/browser_apple.mm")
    endif ()
    if (WIN32)
        list(APPEND APP_SOURCE_FILES "${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/main.cpp")
    elseif (APPLE AND NOT IOS)
        list(APPEND APP_SOURCE_FILES "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/main.cpp")
    elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux")
        list(APPEND APP_SOURCE_FILES "${CMAKE_CURRENT_SOURCE_DIR}/platform/linux/main.cpp")
    endif ()
endif ()

huxerui_add_app(${PROJECT_NAME}
        SOURCES
            ${APP_SOURCE_FILES}
        ${HUXERUI_APP_RESOURCE_OUTPUT_ARGUMENTS}
        BUNDLE_NAME
            "${FREEIDE_APP_NAME}"
        BUNDLE_IDENTIFIER
            "com.xiaoa.freeide"
)

huxerui_add_resources(${PROJECT_NAME} ROOT resources NAMESPACE app)
huxerui_configure_project_app(${PROJECT_NAME})

include(FetchContent)

function(freeide_resolve_editor_source editor name default_path repository commit output_variable)
    set(source_option "FOLIO_${editor}_SOURCE_DIR")
    set(fetch_option "FOLIO_FETCH_${editor}")
    set(${source_option} "" CACHE PATH "Source checkout of ${name}")
    set(${fetch_option} "" CACHE BOOL "Fetch OmniFile's pinned ${name} source")

    # The HuxerUI CLI discovers the mobile library graph in a separate CMake
    # configure. Environment variables can supply the same choices to both.
    set(source_dir "${${source_option}}")
    if (source_dir STREQUAL "")
        set(source_dir "$ENV{${source_option}}")
    endif ()
    set(fetch_source "${${fetch_option}}")
    if (fetch_source STREQUAL "")
        set(fetch_source "$ENV{${fetch_option}}")
    endif ()

    if (source_dir STREQUAL "")
        if (fetch_source)
            string(TOLOWER "freeide_${editor}" content_name)
            # Apply OmniFile patches before registering the library with HuxerUI.
            FetchContent_Declare(${content_name}
                    GIT_REPOSITORY "${repository}"
                    GIT_TAG "${commit}"
                    SOURCE_SUBDIR _freeide_source_only
            )
            FetchContent_MakeAvailable(${content_name})
            FetchContent_GetProperties(${content_name} SOURCE_DIR source_dir)
        else ()
            set(source_dir "${default_path}")
        endif ()
    endif ()

    cmake_path(ABSOLUTE_PATH source_dir BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE)
    file(REAL_PATH "${source_dir}" source_dir)
    if (NOT EXISTS "${source_dir}/CMakeLists.txt")
        set(source_hint "Set ${source_option} to a checkout or enable ${fetch_option}.")
        if (editor STREQUAL "CODEEDITOR")
            string(APPEND source_hint " For the in-repository default, initialize submodules recursively.")
        endif ()
        message(FATAL_ERROR "${name} source checkout not found at '${source_dir}'. ${source_hint}")
    endif ()
    set(${output_variable} "${source_dir}" PARENT_SCOPE)
endfunction()

if (NOT HUXERUI_LIBRARY_GRAPH_ONLY)
    FetchContent_Declare(nlohmann_json
        URL https://codeload.github.com/nlohmann/json/tar.gz/refs/tags/v3.12.0
        URL_HASH SHA256=4b92eb0c06d10683f7447ce9406cb97cd4b453be18d7279320f7b2f025c10187
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(nlohmann_json)
endif ()

# Only desktop PluginKit hosts can attach a local language server.
set(HUXERUI_CODEEDITOR_BUILD_LSP OFF)
if (NOT HUXERUI_LIBRARY_GRAPH_ONLY AND (WIN32 OR
        (FREEIDE_ENABLE_DESKTOP_PLUGINS AND CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin)$")))
    set(HUXERUI_CODEEDITOR_BUILD_LSP ON)
endif ()
set(freeide_editor_base 265aa782f0590274f9c5d6bcd32ea864d6fe06b6)
freeide_resolve_editor_source(CODEEDITOR Lib-CodeEditor "third_party/Lib-CodeEditor"
        https://github.com/HuxerUI/Lib-CodeEditor.git "${freeide_editor_base}"
        freeide_codeeditor_source_dir)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/CodeEditorModalInput.cmake")
huxerui_use_library(${PROJECT_NAME}
        TARGET HuxerUI::CodeEditor
        PATH "${freeide_codeeditor_source_dir}"
)
if (HUXERUI_CODEEDITOR_BUILD_LSP)
    target_link_libraries(${PROJECT_NAME} PRIVATE HuxerUI::CodeEditorLSP)
endif ()

# Resolve the same pinned source during native builds and Android graph discovery.
# The environment override also reaches the SDK CLI's separate graph configure.
set(FREEIDE_TERMINAL_SOURCE_DIR "" CACHE PATH "Source checkout of Lib-Terminal")
set(freeide_terminal_source_dir "${FREEIDE_TERMINAL_SOURCE_DIR}")
if (freeide_terminal_source_dir STREQUAL "")
    set(freeide_terminal_source_dir "$ENV{FREEIDE_TERMINAL_SOURCE_DIR}")
endif ()
if (freeide_terminal_source_dir STREQUAL "")
    FetchContent_Declare(freeide_terminal
        GIT_REPOSITORY https://github.com/HuxerUI/Lib-Terminal.git
        GIT_TAG cbf4c36288f20bdf699c7521f146c715a5f88e2b
        SOURCE_SUBDIR _freeide_source_only
    )
    FetchContent_MakeAvailable(freeide_terminal)
    FetchContent_GetProperties(freeide_terminal SOURCE_DIR freeide_terminal_source_dir)
endif ()
cmake_path(ABSOLUTE_PATH freeide_terminal_source_dir BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE)
if (NOT EXISTS "${freeide_terminal_source_dir}/CMakeLists.txt")
    message(FATAL_ERROR "Lib-Terminal source checkout not found at '${freeide_terminal_source_dir}'. "
        "Set FREEIDE_TERMINAL_SOURCE_DIR to a checkout of the pinned revision.")
endif ()
huxerui_use_library(${PROJECT_NAME}
    TARGET HuxerUI::Terminal
    PATH "${freeide_terminal_source_dir}"
)

# CodeEditor now embeds its own core. OmniFile still needs SweetLine's syntax profiles.
FetchContent_Declare(freeide_sweetline
    GIT_REPOSITORY https://github.com/FinalScave/SweetLine.git
    GIT_TAG 0d0868064a4571406db9f5d4fd640dd27ce61b6b # SweetLine 2.0.0
    GIT_SUBMODULES ""
    SOURCE_SUBDIR _freeide_source_only
)
FetchContent_MakeAvailable(freeide_sweetline)

if (NOT HUXERUI_LIBRARY_GRAPH_ONLY)
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    set(SWEETLINE_BUILD_STATIC ON)
    # Xcode consumes the archive directly through dependencies.rsp.
    if (IOS)
        set(SWEETLINE_MERGE_STATIC_LIBS ON)
    endif ()
    set(SWEETLINE_BUILD_SHARED OFF)
    set(SWEETLINE_BUILD_TESTS OFF)
    set(SWEETLINE_BUILD_ANDROID_JNI OFF)
    set(SWEETLINE_BUILD_APPLE_FRAMEWORK OFF)
    set(SWEETLINE_BUILD_WASM_EMBIND OFF)
    if (IOS AND NOT TARGET SweetLine3p::Oniguruma)
        # Xcode SDK paths use iPhoneSimulator; upstream tests for lowercase simulator.
        string(TOLOWER "${CMAKE_OSX_SYSROOT}" folio_ios_sdk)
        set(freeide_onig_arch "${CMAKE_OSX_ARCHITECTURES}")
        if (folio_ios_sdk MATCHES "iphonesimulator")
            set(freeide_onig_arch "simulator-${freeide_onig_arch}")
        endif ()
        set(freeide_onig_dir "${freeide_sweetline_SOURCE_DIR}/3dparty/oniguruma")
        set(freeide_onig_archive "${freeide_onig_dir}/lib/ios/${freeide_onig_arch}/release/libonig.a")
        if (NOT EXISTS "${freeide_onig_archive}")
            message(FATAL_ERROR "Missing Oniguruma archive for ${CMAKE_OSX_SYSROOT}: ${freeide_onig_archive}")
        endif ()
        add_library(freeide_ios_oniguruma STATIC IMPORTED GLOBAL)
        set_target_properties(freeide_ios_oniguruma PROPERTIES
            IMPORTED_LOCATION "${freeide_onig_archive}"
            INTERFACE_INCLUDE_DIRECTORIES "${freeide_onig_dir}/include"
            INTERFACE_COMPILE_DEFINITIONS "ONIG_STATIC=ON")
        add_library(SweetLine3p::Oniguruma ALIAS freeide_ios_oniguruma)
    endif ()
    add_subdirectory("${freeide_sweetline_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/sweetline" EXCLUDE_FROM_ALL)
endif ()

# Embed the bundled SweetLine profiles so syntax highlighting works without
# filesystem access at runtime. Byte arrays avoid compiler string-literal length
# limits (MSVC C2026) and preserve the profile bytes independently of source encoding.
set(folio_syntax_include "${CMAKE_CURRENT_BINARY_DIR}/freeide-syntax-include")
set(profile_data "")
set(profiles "")
string(REPEAT "[0-9a-f][0-9a-f]" 16 byte_row)
foreach (language IN ITEMS "c|C" "cpp|C++" "csharp|C#" "css|CSS" "go|Go" "java|Java"
        "javascript|JavaScript" "json|JSON" "kotlin|Kotlin" "python|Python" "rust|Rust" "shell|Shell"
        "sql|SQL" "swift|Swift" "typescript|TypeScript" "yaml|YAML"
        # Register imported syntaxes before the profiles that embed them.
        "html|HTML" "jsx|JSX" "tsx|TSX" "dart|Dart" "lua|Lua" "xml|XML" "toml|TOML"
        "groovy|Groovy" "tiecode|Tiecode" "markdown|Markdown")
    string(REPLACE "|" ";" language "${language}")
    list(GET language 0 id)
    list(GET language 1 label)
    set(profile "${id}")
    if (id STREQUAL "json")
        set(profile json-sweetline)
    endif ()
    set(path "${freeide_sweetline_SOURCE_DIR}/syntaxes/${profile}.json")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
    file(READ "${path}" syntax HEX)
    string(REGEX REPLACE "(${byte_row})" "\\1\n    " syntax "${syntax}")
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "'\\\\x\\1', " syntax "${syntax}")
    string(APPEND profile_data "constexpr char syntax_${id}[]{\n    ${syntax}'\\0'\n};\n")
    string(APPEND profiles
            "    {{\"${id}\", \"${label}\"}, {syntax_${id}, sizeof(syntax_${id}) - 1}},\n")
endforeach ()
file(CONFIGURE OUTPUT "${folio_syntax_include}/freeide_syntax_profiles.inc"
        CONTENT "@profile_data@\nconstexpr SyntaxProfile profiles[]{\n@profiles@};\n" @ONLY)

# The Android shell's library graph is configured without the Android toolchain.
if (WIN32 OR ANDROID OR HUXERUI_LIBRARY_GRAPH_ONLY OR
        ((CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_SYSTEM_NAME STREQUAL "Darwin") AND FREEIDE_ENABLE_DESKTOP_PLUGINS))
    include(plugin-sdk/PluginKitHost.cmake)
endif ()

if(NOT HUXERUI_LIBRARY_GRAPH_ONLY)
    # Built-in plugins consume the public interfaces directly, independent of
    # optional dynamic PluginKit hosting and its SDK export target.
    add_subdirectory(plugins/terminal)
    target_link_libraries(${PROJECT_NAME} PRIVATE freeide_builtin_terminal)
    target_compile_definitions(${PROJECT_NAME} PRIVATE FREEIDE_HAS_BUILTIN_TERMINAL=1)
    if (HUXERUI_CODEEDITOR_BUILD_LSP AND TARGET HuxerUI::CodeEditorLSP)
        add_library(freeide_builtin_lsp STATIC plugins/lsp/plugin.cpp plugins/lsp/profile.cpp plugins/lsp/interaction.cpp)
        target_compile_features(freeide_builtin_lsp PRIVATE cxx_std_20)
        target_compile_definitions(freeide_builtin_lsp PRIVATE FREEIDE_LSP_BUILTIN=1)
        target_include_directories(freeide_builtin_lsp PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/plugins/lsp"
            "${CMAKE_CURRENT_SOURCE_DIR}/plugin-sdk"
        )
        target_link_libraries(freeide_builtin_lsp PRIVATE
            HuxerUI::CodeEditor HuxerUI::CodeEditorLSP HuxerUI::PluginKit
            nlohmann_json::nlohmann_json)
        set_target_properties(freeide_builtin_lsp PROPERTIES POSITION_INDEPENDENT_CODE ON)
        target_link_libraries(${PROJECT_NAME} PRIVATE freeide_builtin_lsp)
        target_compile_definitions(${PROJECT_NAME} PRIVATE FREEIDE_HAS_BUILTIN_LSP=1)
    endif ()
    target_compile_definitions(${PROJECT_NAME} PRIVATE FREEIDE_APP_VERSION="${PROJECT_VERSION}")
    target_compile_options(${PROJECT_NAME} PRIVATE $<$<COMPILE_LANG_AND_ID:CXX,MSVC>:/bigobj>)
    target_link_libraries(${PROJECT_NAME} PRIVATE nlohmann_json::nlohmann_json SweetLine::sweetline_static)
    target_include_directories(${PROJECT_NAME} PRIVATE "${folio_syntax_include}")
    if (APPLE)
        set_property(TARGET ${PROJECT_NAME} PROPERTY OBJCXX_STANDARD 20)
    elseif (WIN32)
        target_compile_definitions(${PROJECT_NAME} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        target_link_libraries(${PROJECT_NAME} PRIVATE shell32)
    elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux")
        find_package(PkgConfig REQUIRED)
        pkg_check_modules(FOLIO_GIO REQUIRED IMPORTED_TARGET gio-2.0)
        pkg_check_modules(FOLIO_GTK4 REQUIRED IMPORTED_TARGET gtk4>=4.14)
        target_link_libraries(${PROJECT_NAME} PRIVATE PkgConfig::FOLIO_GIO PkgConfig::FOLIO_GTK4)
        option(FREEIDE_PLUGIN_FD_FALLBACK "Support Linux containers unable to load plugins via /proc/self/fd" OFF)
        if (FREEIDE_ENABLE_DESKTOP_PLUGINS AND FREEIDE_PLUGIN_FD_FALLBACK)
            target_sources(${PROJECT_NAME} PRIVATE platform/linux/plugin_loader.cpp)
            target_link_options(${PROJECT_NAME} PRIVATE "LINKER:--wrap=dlopen")
        endif ()
        if (FOLIO_GTK4_VERSION VERSION_LESS 4.16)
            target_sources(${PROJECT_NAME} PRIVATE platform/linux/gtk_snapshot.cpp)
            if (TARGET HuxerUI::huxerui_static)
                target_link_options(${PROJECT_NAME} PRIVATE "LINKER:--wrap=gtk_snapshot_transform_matrix")
            else ()
                set_source_files_properties(platform/linux/gtk_snapshot.cpp PROPERTIES COMPILE_DEFINITIONS FREEIDE_SHARED_GTK_FIX)
                target_link_options(${PROJECT_NAME} PRIVATE "LINKER:--export-dynamic-symbol=gtk_snapshot_transform_matrix")
                target_link_libraries(${PROJECT_NAME} PRIVATE ${CMAKE_DL_LIBS})
            endif ()
        endif ()
    endif ()
    if (FREEIDE_ENABLE_WEBVIEW AND (WIN32 OR CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin)$"))
        if (NOT WIN32 AND NOT FREEIDE_ENABLE_DESKTOP_PLUGINS)
            message(FATAL_ERROR "Browser previews require FREEIDE_ENABLE_DESKTOP_PLUGINS")
        endif ()
        if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
            find_package(PkgConfig REQUIRED)
            pkg_check_modules(FREEIDE_WEBKIT REQUIRED webkitgtk-6.0>=2.40)
        endif ()
        set(freeide_webview_patch)
        if (CMAKE_SYSTEM_NAME STREQUAL "Darwin")
            set(freeide_webview_patch PATCH_COMMAND "${CMAKE_COMMAND}" -P
                "${CMAKE_CURRENT_SOURCE_DIR}/cmake/WebViewMacOSBool.cmake")
        endif ()
        FetchContent_Declare(freeide_webview
            GIT_REPOSITORY https://github.com/HuxerUI/Lib-WebView.git
            GIT_TAG c14791653131e206246352c3196ef6d920d48224
            ${freeide_webview_patch}
            SOURCE_SUBDIR _freeide_source_only)
        FetchContent_MakeAvailable(freeide_webview)
        huxerui_use_library(${PROJECT_NAME} TARGET HuxerUI::WebView PATH "${freeide_webview_SOURCE_DIR}")
        if (CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND TARGET webview)
            # The static WebView uses CGRectZero and NSAppearance on both Mac architectures.
            target_link_libraries(${PROJECT_NAME} PRIVATE "-framework CoreGraphics" "-framework AppKit" "-framework Foundation" "-framework WebKit")
            # Lib-WebView c147916 uses two cookie constants absent from Foundation.
            # Limit the literal keys to the affected Objective-C++ implementation.
            set_property(SOURCE "${freeide_webview_SOURCE_DIR}/platform/macos/src/webview_macos.mm"
                TARGET_DIRECTORY webview APPEND PROPERTY COMPILE_DEFINITIONS
                [[NSHTTPCookieSameSiteNone=@"None"]]
                [[NSHTTPCookieHttpOnly=@"HttpOnly"]])
        endif ()
        target_sources(${PROJECT_NAME} PRIVATE desktop/browser_preview.cpp)
        set(FREEIDE_HAS_WEBVIEW ON)
    endif ()
    file(CONFIGURE OUTPUT "${folio_syntax_include}/freeide_browser_config.h"
        CONTENT "#cmakedefine FREEIDE_HAS_WEBVIEW 1\n")
    if (IOS)
        # HuxerUI's iOS core collects registered HuxerUI libraries. Xcode also
        # needs the ordinary CMake archives used by those libraries.
        file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/huxerui-ios/${PROJECT_NAME}/dependencies.rsp" CONTENT
                "\"$<TARGET_FILE:SweetLine::sweetline_static>\"\n-liconv\n")
    endif ()
endif()

if (FREEIDE_BUILD_TESTS AND NOT HUXERUI_LIBRARY_GRAPH_ONLY)
    enable_testing()
    add_subdirectory(tests)
endif ()
