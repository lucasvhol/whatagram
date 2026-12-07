# Telezap: native WhatsApp desktop client with a Telegram Desktop-style UI.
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

project(Telezap
    LANGUAGES C CXX
    VERSION 1.6.6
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

# Build the composer line-height fix against the pinned lib_ui revision
# without modifying the submodule checkout.
find_package(Git REQUIRED)
set(_lib_ui_input_field "${submodules_loc}/lib_ui/ui/widgets/fields/input_field.cpp")
set(_input_field_patch "${CMAKE_CURRENT_SOURCE_DIR}/third_party/patches/lib_ui-input-field-line-height.patch")
set(_patched_lib_ui "${CMAKE_CURRENT_BINARY_DIR}/patched_lib_ui")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_input_field_patch}")
configure_file("${_lib_ui_input_field}" "${_patched_lib_ui}/input_field.cpp" COPYONLY)
execute_process(
    COMMAND "${GIT_EXECUTABLE}" apply --no-index -p4 "${_input_field_patch}"
    WORKING_DIRECTORY "${_patched_lib_ui}"
    COMMAND_ERROR_IS_FATAL ANY
)
get_target_property(_lib_ui_sources lib_ui SOURCES)
list(REMOVE_ITEM _lib_ui_sources "${_lib_ui_input_field}")
set_property(TARGET lib_ui PROPERTY SOURCES "${_lib_ui_sources}")
target_sources(lib_ui PRIVATE "${_patched_lib_ui}/input_field.cpp")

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
add_library(telezap_ffi INTERFACE)
add_library(telezap::ffi ALIAS telezap_ffi)
target_link_libraries(telezap_ffi INTERFACE tz_ffi)
# SQLCipher inside tz-ffi uses libcrypto; the Rust static library does not bundle it.
find_package(OpenSSL REQUIRED)
target_link_libraries(telezap_ffi INTERFACE OpenSSL::Crypto)
target_include_directories(telezap_ffi INTERFACE "${tz_cxx_include_dir}")
if (WIN32)
    # std/tokio/OpenSSL system deps of the Rust static library.
    target_link_libraries(telezap_ffi INTERFACE
        ws2_32 userenv ntdll bcrypt advapi32 crypt32 user32 kernel32 synchronization)
endif()

enable_testing()
add_subdirectory(app)
