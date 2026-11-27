# SPDX-License-Identifier: GPL-3.0-or-later
add_executable(e1_lib_ui WIN32)
init_target(e1_lib_ui)

target_sources(e1_lib_ui PRIVATE main.cpp)
target_link_libraries(e1_lib_ui
PRIVATE
    desktop-app::lib_ui
    desktop-app::lib_qr
)

if (WIN32)
    # Copy Qt runtime DLLs and plugins next to the executable.
    get_target_property(_qmake Qt6::qmake IMPORTED_LOCATION)
    get_filename_component(_qt_bin "${_qmake}" DIRECTORY)
    add_custom_command(TARGET e1_lib_ui POST_BUILD
        COMMAND "${_qt_bin}/windeployqt.exe" --no-translations --no-system-d3d-compiler
                --no-opengl-sw --no-compiler-runtime "$<TARGET_FILE:e1_lib_ui>"
        COMMENT "windeployqt e1_lib_ui"
        VERBATIM
    )
endif()
