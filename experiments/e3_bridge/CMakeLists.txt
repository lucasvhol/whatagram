# SPDX-License-Identifier: GPL-3.0-or-later
add_executable(e3_bridge)
target_sources(e3_bridge PRIVATE main.cpp)
target_compile_features(e3_bridge PRIVATE cxx_std_20)
target_link_libraries(e3_bridge PRIVATE Qt6::Core telezap::ffi)

get_target_property(_qmake Qt6::qmake IMPORTED_LOCATION)
get_filename_component(_qt_bin "${_qmake}" DIRECTORY)
add_custom_command(TARGET e3_bridge POST_BUILD
    COMMAND "${_qt_bin}/windeployqt.exe" --no-translations --no-system-d3d-compiler
            --no-opengl-sw --no-compiler-runtime "$<TARGET_FILE:e3_bridge>"
    VERBATIM
)
