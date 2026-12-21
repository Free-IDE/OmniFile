if (NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT FREEIDE_ENABLE_DESKTOP_PLUGINS)
    return()
endif ()
if (NOT TARGET HuxerUI::testing OR NOT TARGET HuxerUI::PluginKit)
    message(FATAL_ERROR "Native desktop plugin tests require HuxerUI::testing and HuxerUI::PluginKit")
endif ()

add_library(freeide_editor_test_fixture MODULE ../fixtures/editor_extension.cpp)
target_compile_features(freeide_editor_test_fixture PRIVATE cxx_std_20)
target_include_directories(freeide_editor_test_fixture PRIVATE "${PROJECT_SOURCE_DIR}/plugin-sdk")
get_target_property(freeide_pluginkit_headers HuxerUI::PluginKit INTERFACE_INCLUDE_DIRECTORIES)
target_include_directories(freeide_editor_test_fixture PRIVATE ${freeide_pluginkit_headers})
target_link_libraries(freeide_editor_test_fixture PRIVATE HuxerUI::huxerui)
_hpk_set_abi(freeide_editor_test_fixture)
huxerui_add_resources(freeide_editor_test_fixture ROOT ../fixtures/resources NAMESPACE fixture_ui)
get_target_property(fixture_resources freeide_editor_test_fixture HUXERUI_RESOURCE_PACKAGE)

set(freeide_fixture_package "${CMAKE_CURRENT_BINARY_DIR}/fixture-package/$<CONFIG>")
add_custom_target(freeide_editor_test_fixture_package
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${freeide_fixture_package}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:freeide_editor_test_fixture>"
        "${freeide_fixture_package}/plugin.so"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${fixture_resources}" "${freeide_fixture_package}/resources"
    DEPENDS freeide_editor_test_fixture
    VERBATIM)

file(GLOB freeide_desktop_test_sources CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/src/*.cpp")
add_executable(folio_desktop_plugin_tests ../desktop_plugins.cpp ${freeide_desktop_test_sources})
target_compile_features(folio_desktop_plugin_tests PRIVATE cxx_std_20)
if (FREEIDE_PLUGIN_FD_FALLBACK)
    target_sources(folio_desktop_plugin_tests PRIVATE ../../platform/linux/plugin_loader.cpp)
    target_link_options(folio_desktop_plugin_tests PRIVATE "LINKER:--wrap=dlopen")
endif ()
target_compile_definitions(folio_desktop_plugin_tests PRIVATE
    FREEIDE_HAS_PLUGINKIT=1 FREEIDE_UI_TEST=1
    FREEIDE_APP_NAME="${FREEIDE_APP_NAME}"
    FREEIDE_APP_VERSION="${PROJECT_VERSION}"
    FREEIDE_PLUGIN_TARGET="${freeide_plugin_target}")
target_include_directories(folio_desktop_plugin_tests PRIVATE
    "${PROJECT_SOURCE_DIR}/plugin-sdk" "${folio_syntax_include}")
huxerui_enable_codegen(folio_desktop_plugin_tests)
huxerui_add_resources(folio_desktop_plugin_tests ROOT ../../resources NAMESPACE app)
_huxerui_append_resource_package_input(folio_desktop_plugin_tests "${HUXERUI_BUILTIN_RESOURCE_PACKAGE}")
huxerui_use_library(folio_desktop_plugin_tests TARGET HuxerUI::CodeEditorLSP)
target_link_libraries(folio_desktop_plugin_tests PRIVATE
    SweetLine::sweetline_static HuxerUI::testing HuxerUI::PluginKit
    nlohmann_json::nlohmann_json PkgConfig::FOLIO_GIO PkgConfig::FOLIO_GTK4)
_hpk_set_abi(folio_desktop_plugin_tests)
add_dependencies(folio_desktop_plugin_tests freeide_editor_test_fixture_package hpk)
get_property(freeide_desktop_test_resources TARGET folio_desktop_plugin_tests PROPERTY HUXERUI_RESOURCE_PACKAGE)
add_test(NAME folio.desktop_plugins COMMAND folio_desktop_plugin_tests
    "${freeide_desktop_test_resources}" "${freeide_fixture_package}" "$<TARGET_FILE:hpk>")
set_tests_properties(folio.desktop_plugins PROPERTIES TIMEOUT 60)

set(FREEIDE_MARKDOWN_TEST_PACKAGE "" CACHE PATH "Independently built native Markdown provider directory for integration tests")
if (FREEIDE_MARKDOWN_TEST_PACKAGE)
    add_test(NAME folio.markdown_provider COMMAND folio_desktop_plugin_tests --markdown
        "${freeide_desktop_test_resources}" "${FREEIDE_MARKDOWN_TEST_PACKAGE}" "$<TARGET_FILE:hpk>")
    set_tests_properties(folio.markdown_provider PROPERTIES TIMEOUT 30)
endif ()

set(OMNIFILE_SVG_TEST_PACKAGE "" CACHE PATH "Built SVG plugin package directory for integration tests")
if (OMNIFILE_SVG_TEST_PACKAGE)
    add_test(NAME folio.svg_provider COMMAND folio_desktop_plugin_tests --svg
        "${freeide_desktop_test_resources}" "${OMNIFILE_SVG_TEST_PACKAGE}" "$<TARGET_FILE:hpk>")
    set_tests_properties(folio.svg_provider PROPERTIES TIMEOUT 30)
endif ()

set(OMNIFILE_TOOLS_TEST_PACKAGE "" CACHE PATH "Built optional editor tools package directory for integration tests")
if (OMNIFILE_TOOLS_TEST_PACKAGE)
    add_test(NAME folio.editor_tools COMMAND folio_desktop_plugin_tests --tools
        "${freeide_desktop_test_resources}" "${OMNIFILE_TOOLS_TEST_PACKAGE}" "$<TARGET_FILE:hpk>")
    set_tests_properties(folio.editor_tools PROPERTIES TIMEOUT 40)
endif ()
