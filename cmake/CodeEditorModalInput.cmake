# Build the modal-input API from a pinned snapshot, never from a modified checkout.
# Keep the upstream directory name and HuxerUIProject.cmake so mobile graph names
# and the ordinary desktop target names stay identical to Lib-CodeEditor.
find_package(Git REQUIRED)
set(freeide_editor_patches "${CMAKE_CURRENT_LIST_DIR}/patches/codeeditor-modal-input.patch"
    "${CMAKE_CURRENT_LIST_DIR}/patches/codeeditor-snapshot.patch"
    "${CMAKE_CURRENT_LIST_DIR}/patches/codeeditor-lsp.patch")
execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD
    WORKING_DIRECTORY "${freeide_codeeditor_source_dir}"
    OUTPUT_VARIABLE freeide_editor_head OUTPUT_STRIP_TRAILING_WHITESPACE
    COMMAND_ERROR_IS_FATAL ANY)
if (NOT freeide_editor_head STREQUAL freeide_editor_base)
    message(FATAL_ERROR "OmniFile's CodeEditor patch requires ${freeide_editor_base}; "
        "'${freeide_codeeditor_source_dir}' is at ${freeide_editor_head}.")
endif ()
set(freeide_editor_patch_hashes "")
foreach (freeide_editor_patch IN LISTS freeide_editor_patches)
    file(SHA256 "${freeide_editor_patch}" freeide_editor_patch_sha)
    string(APPEND freeide_editor_patch_hashes "${freeide_editor_patch_sha}\n")
endforeach ()
file(SHA256 "${CMAKE_CURRENT_LIST_FILE}" freeide_editor_helper_sha)
string(SHA256 freeide_editor_key
    "${freeide_editor_base}|${freeide_editor_patch_hashes}|${freeide_editor_helper_sha}")
set(freeide_editor_copy "${CMAKE_BINARY_DIR}/freeide-codeeditor/${freeide_editor_key}/Lib-CodeEditor")
set(freeide_editor_stamp "${freeide_editor_copy}/.freeide-patch")
# An in-repository build must not let git apply discover the enclosing OmniFile
# repository: Git otherwise skips paths relative to that repository's subdirectory.
cmake_path(GET freeide_editor_copy PARENT_PATH freeide_editor_apply_ceiling)
file(MAKE_DIRECTORY "${freeide_editor_apply_ceiling}")
file(REAL_PATH "${freeide_editor_apply_ceiling}" freeide_editor_apply_ceiling)
set(freeide_editor_apply "${CMAKE_COMMAND}" -E env --unset=GIT_DIR --unset=GIT_WORK_TREE
    --unset=GIT_INDEX_FILE "GIT_CEILING_DIRECTORIES=${freeide_editor_apply_ceiling}" "${GIT_EXECUTABLE}" apply)
if (NOT EXISTS "${freeide_editor_stamp}")
    # Only this exact private staging directory may be replaced after an interrupted configure.
    cmake_path(ABSOLUTE_PATH freeide_editor_copy NORMALIZE OUTPUT_VARIABLE freeide_editor_copy_absolute)
    cmake_path(ABSOLUTE_PATH CMAKE_BINARY_DIR NORMALIZE OUTPUT_VARIABLE freeide_editor_binary_absolute)
    if (NOT freeide_editor_copy_absolute STREQUAL
            "${freeide_editor_binary_absolute}/freeide-codeeditor/${freeide_editor_key}/Lib-CodeEditor"
            OR IS_SYMLINK "${freeide_editor_copy}")
        message(FATAL_ERROR "Unsafe CodeEditor staging path: ${freeide_editor_copy}")
    endif ()
    file(REMOVE_RECURSE "${freeide_editor_copy}")
    file(MAKE_DIRECTORY "${freeide_editor_copy}")
    set(freeide_editor_archive "${freeide_editor_copy}/base.tar")
    execute_process(COMMAND "${GIT_EXECUTABLE}" archive --format=tar
        "--output=${freeide_editor_archive}" "${freeide_editor_base}"
        CMakeLists.txt HuxerUIProject.cmake include src
        WORKING_DIRECTORY "${freeide_codeeditor_source_dir}" COMMAND_ERROR_IS_FATAL ANY)
    file(ARCHIVE_EXTRACT INPUT "${freeide_editor_archive}" DESTINATION "${freeide_editor_copy}")
    file(REMOVE "${freeide_editor_archive}")
    foreach (freeide_editor_patch IN LISTS freeide_editor_patches)
        execute_process(COMMAND ${freeide_editor_apply} --check --whitespace=error "${freeide_editor_patch}"
            WORKING_DIRECTORY "${freeide_editor_copy}" COMMAND_ERROR_IS_FATAL ANY)
        execute_process(COMMAND ${freeide_editor_apply} --whitespace=error "${freeide_editor_patch}"
            WORKING_DIRECTORY "${freeide_editor_copy}" COMMAND_ERROR_IS_FATAL ANY)
    endforeach ()
    # Git can report success while skipping all paths inside a parent repository.
    file(READ "${freeide_editor_copy}/include/huxerui/codeeditor/model.h" freeide_editor_model)
    if (NOT freeide_editor_model MATCHES "CaretShape caret_shape" OR
            NOT freeide_editor_model MATCHES "bool text_input_enabled")
        message(FATAL_ERROR "CodeEditor input and caret patch was skipped")
    endif ()
    file(WRITE "${freeide_editor_stamp}" "${freeide_editor_base}\n${freeide_editor_patch_hashes}")
endif ()
# Detect incomplete or externally changed patch files instead of silently skipping them.
foreach (freeide_editor_patch IN LISTS freeide_editor_patches)
    execute_process(COMMAND ${freeide_editor_apply} --reverse --check "${freeide_editor_patch}"
        WORKING_DIRECTORY "${freeide_editor_copy}" COMMAND_ERROR_IS_FATAL ANY)
endforeach ()
set(freeide_codeeditor_source_dir "${freeide_editor_copy}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${freeide_editor_patches})
