# Whatagram: native WhatsApp desktop client with a Telegram Desktop-style UI.
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Builds against stock (shared, prebuilt) Qt 6 and vcpkg-provided native libs,
# reusing desktop-app's cmake_helpers in DESKTOP_APP_USE_PACKAGED mode instead
# of tdesktop's static, patched toolchain.

cmake_minimum_required(VERSION 3.25...3.31)
set_property(GLOBAL PROPERTY USE_FOLDERS ON)

# Prebuilt Qt and Rust link the DLL CRT; cmake_helpers defaults to the static
# one. Must be set before variables.cmake caches its own default.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL" CACHE STRING "")
set(VCPKG_TARGET_TRIPLET "x64-windows-static-md" CACHE STRING "")

project(Whatagram
    LANGUAGES C CXX
    VERSION 1.12.4
    DESCRIPTION "Native WhatsApp desktop client"
)

set(DESKTOP_APP_USE_PACKAGED ON CACHE BOOL "" FORCE)
set(DESKTOP_APP_DISABLE_CRASH_REPORTS ON CACHE BOOL "" FORCE)
set(DESKTOP_APP_DISABLE_AUTOUPDATE ON CACHE BOOL "" FORCE)
# Bundled static Qt plugins (kimageformats etc.) only apply to static Qt.
set(DESKTOP_APP_DISABLE_QT_PLUGINS ON CACHE BOOL "" FORCE)

get_filename_component(third_party_loc "third_party" REALPATH)
get_filename_component(submodules_loc "third_party" REALPATH)
get_filename_component(cmake_helpers_loc "cmake" REALPATH)

include(${cmake_helpers_loc}/variables.cmake)
include(${cmake_helpers_loc}/nice_target_sources.cmake)
include(${cmake_helpers_loc}/target_compile_options_if_exists.cmake)
include(${cmake_helpers_loc}/target_link_frameworks.cmake)
include(${cmake_helpers_loc}/target_link_options_if_exists.cmake)
include(${cmake_helpers_loc}/init_target.cmake)
include(${cmake_helpers_loc}/generate_target.cmake)
include(${cmake_helpers_loc}/nuget.cmake)
include(${cmake_helpers_loc}/target_prepare_qrc.cmake)
include(${cmake_helpers_loc}/options.cmake)
include(${cmake_helpers_loc}/external/qt/package.cmake)

# tdesktop links /DEPENDENTLOADFLAG:0x800 (LOAD_LIBRARY_SEARCH_SYSTEM32): safe
# with its static Qt, but it stops the loader from finding shared Qt DLLs next
# to our executables (STATUS_DLL_NOT_FOUND). Drop it; revisit DLL-planting
# hardening (e.g. 0x200 | 0x800 = application dir + System32) in M10.
get_target_property(_common_link_opts common_options INTERFACE_LINK_OPTIONS)
list(FILTER _common_link_opts EXCLUDE REGEX "DEPENDENTLOADFLAG")
set_target_properties(common_options PROPERTIES INTERFACE_LINK_OPTIONS "${_common_link_opts}")

# Only the externals lib_ui/lib_base/lib_crl/lib_rpl/lib_qr need.
set(desktop_app_skip_libs
    angle auto_updates boost cld3 cmark_gfm dispatch ffmpeg glib glibmm hunspell
    iconv kcoreaddons microtex minizip openal openh264 opus pango rnnoise tde2e
    tdesktop_rust tlottie tmc ton variant vpx wallet_engine webrtc
)
add_subdirectory(${cmake_helpers_loc} cmake_helpers)

add_subdirectory(third_party/lib_rpl)
add_subdirectory(third_party/lib_crl)
add_subdirectory(third_party/lib_base)
add_subdirectory(third_party/codegen)
# Host code generators link shared Qt; make them runnable during the build
# without putting Qt on PATH.
foreach (tool codegen_emoji codegen_lang codegen_style)
    add_custom_target(${tool}_qt_runtime
        COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:${tool}>
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:${tool}> $<TARGET_FILE_DIR:${tool}>
        COMMAND_EXPAND_LISTS
    )
    set_target_properties(${tool}_qt_runtime PROPERTIES FOLDER "(gen)")
    add_dependencies(${tool} ${tool}_qt_runtime)
endforeach()
add_subdirectory(third_party/lib_ui)

# Build fixes against the pinned lib_ui revision without modifying the
# submodule checkout: each patched file is copied to the build tree, patched
# there, and compiled in place of the original.
find_package(Git REQUIRED)
set(_patched_lib_ui "${CMAKE_CURRENT_BINARY_DIR}/patched_lib_ui")
function(whatagram_patch_lib_ui relative_path patch_name)
    set(_original "${submodules_loc}/lib_ui/${relative_path}")
    set(_patch "${CMAKE_CURRENT_SOURCE_DIR}/third_party/patches/${patch_name}")
    get_filename_component(_name "${relative_path}" NAME)
    # The patch names the file as a/<relative_path>: strip a/ and its folders.
    string(REGEX MATCHALL "/" _slashes "${relative_path}")
    list(LENGTH _slashes _depth)
    math(EXPR _strip "${_depth} + 1")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_patch}")
    configure_file("${_original}" "${_patched_lib_ui}/${_name}" COPYONLY)
    # The build folder may sit inside this repository's work tree, where
    # git apply treats the bare file name as outside the current folder,
    # prints "Skipped patch" and still succeeds: stop it from finding the
    # repository, and check the result.
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env "GIT_CEILING_DIRECTORIES=${CMAKE_CURRENT_BINARY_DIR}"
            "${GIT_EXECUTABLE}" apply --no-index -v -p${_strip} "${_patch}"
        WORKING_DIRECTORY "${_patched_lib_ui}"
        OUTPUT_VARIABLE _apply_output
        ERROR_VARIABLE _apply_output
        COMMAND_ERROR_IS_FATAL ANY
    )
    if (NOT _apply_output MATCHES "Applied patch ${_name} cleanly")
        message(FATAL_ERROR "lib_ui patch ${patch_name} was not applied:\n${_apply_output}")
    endif()
    get_target_property(_sources lib_ui SOURCES)
    list(REMOVE_ITEM _sources "${_original}")
    set_property(TARGET lib_ui PROPERTY SOURCES "${_sources}")
    target_sources(lib_ui PRIVATE "${_patched_lib_ui}/${_name}")
endfunction()
# Composer line height.
whatagram_patch_lib_ui(ui/widgets/fields/input_field.cpp lib_ui-input-field-line-height.patch)
whatagram_patch_lib_ui(ui/emoji_config.cpp lib_ui-emoji-custom-sizes.patch)
whatagram_patch_lib_ui(ui/style/style_core_font.cpp lib_ui-font-antialias.patch)
if (WIN32)
    # Window state changes (maximize corners, size constraints) were never
    # connected: "QObject::connect(QWindow, Unknown): invalid nullptr" (LOG-01).
    whatagram_patch_lib_ui(ui/platform/win/ui_window_win.cpp lib_ui-window-state-connect.patch)
    if (Qt6_VERSION VERSION_GREATER_EQUAL 6.11)
        # Activating child popup windows breaks submenu clicks with stock Qt.
        whatagram_patch_lib_ui(ui/widgets/popup_menu.cpp lib_ui-popup-menu-activation.patch)
    endif()
endif()

add_subdirectory(third_party/lib_qr)

# ---- Rust core (tz-ffi static library) via Corrosion.
include(FetchContent)
FetchContent_Declare(Corrosion
    GIT_REPOSITORY https://github.com/corrosion-rs/corrosion.git
    GIT_TAG v0.6.1
)
FetchContent_MakeAvailable(Corrosion)
corrosion_import_crate(MANIFEST_PATH core/Cargo.toml CRATES tz-ffi LOCKED)
# tz-ffi's build.rs copies the generated cxx headers here.
set(tz_cxx_include_dir "${CMAKE_BINARY_DIR}/tz_ffi_include")
corrosion_set_env_vars(tz_ffi "TZ_CXX_INCLUDE_DIR=${tz_cxx_include_dir}" "WHATAGRAM_VERSION=${PROJECT_VERSION}")
add_library(whatagram_ffi INTERFACE)
add_library(whatagram::ffi ALIAS whatagram_ffi)
target_link_libraries(whatagram_ffi INTERFACE tz_ffi)
# SQLCipher inside tz-ffi uses libcrypto; the Rust static library does not bundle it.
find_package(OpenSSL REQUIRED)
target_link_libraries(whatagram_ffi INTERFACE OpenSSL::Crypto)
target_include_directories(whatagram_ffi INTERFACE "${tz_cxx_include_dir}")
if (WIN32)
    # std/tokio/OpenSSL system deps of the Rust static library.
    target_link_libraries(whatagram_ffi INTERFACE
        ws2_32 userenv ntdll bcrypt advapi32 crypt32 user32 kernel32 synchronization)
endif()

enable_testing()
add_subdirectory(app)
