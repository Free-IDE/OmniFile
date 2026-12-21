add_library(freeide_builtin_terminal STATIC terminal_plugin.cpp)
huxerui_enable_codegen(freeide_builtin_terminal)
target_compile_features(freeide_builtin_terminal PUBLIC cxx_std_20)
target_include_directories(freeide_builtin_terminal PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../plugin-sdk"
)
target_link_libraries(freeide_builtin_terminal PUBLIC HuxerUI::Terminal)
if (TARGET HuxerUI::huxerui)
    target_link_libraries(freeide_builtin_terminal PUBLIC HuxerUI::huxerui)
elseif (TARGET HuxerUI::huxerui_static)
    target_link_libraries(freeide_builtin_terminal PUBLIC HuxerUI::huxerui_static)
endif ()
set_target_properties(freeide_builtin_terminal PROPERTIES POSITION_INDEPENDENT_CODE ON)
if (MSVC)
    target_compile_options(freeide_builtin_terminal PRIVATE /utf-8 /bigobj)
    target_compile_definitions(freeide_builtin_terminal PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif ()
