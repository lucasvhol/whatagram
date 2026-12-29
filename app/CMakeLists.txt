# SPDX-License-Identifier: GPL-3.0-or-later
add_executable(Whatagram WIN32)
init_target(Whatagram)
# The product is Whatagram (the target keeps its old name in the build).
set_target_properties(Whatagram PROPERTIES OUTPUT_NAME Whatagram)
target_compile_definitions(Whatagram PRIVATE WHATAGRAM_VERSION="${PROJECT_VERSION}")
if (WIN32)
    configure_file(Resources/whatagram.rc.in whatagram.rc @ONLY)
    target_sources(Whatagram PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/whatagram.rc")
endif()

get_filename_component(src_loc SourceFiles REALPATH)

generate_styles(Whatagram ${src_loc}
    "whatagram.style;window/shared_media/shared_media.style"
    "${submodules_loc}/lib_ui/ui/colors.palette")

nice_target_sources(Whatagram ${src_loc}
PRIVATE
    main.cpp
    core/application.cpp
    core/application.h
    bridge/bridge.cpp
    perf/perf_probe.cpp
    perf/perf_probe.h
    bridge/bridge.h
    bridge/event_coalescing.h
    ui/fallback_title.cpp
    ui/fallback_title.h
    ui/spell_check.cpp
    ui/spell_check.h
    ui/text_match.cpp
    ui/text_match.h
    ui/official_avatar.cpp
    ui/official_avatar.h
    ui/communities_state.cpp
    ui/communities_state.h
    ui/helpers.cpp
    ui/image_cache.h
    ui/preview_decode.cpp
    ui/thumbnail_blur.cpp
    ui/thumbnail_blur.h
    ui/preview_decode.h
    ui/userpic_loader.cpp
    ui/userpic_loader.h
    ui/box_button.cpp
    ui/box_button.h
    ui/box_chrome.cpp
    ui/box_chrome.h
    ui/toggle_row.cpp
    ui/toggle_row.h
    ui/fade.cpp
    ui/fade.h
    ui/wa_markup.cpp
    ui/wa_markup.h
    ui/sticker_player.cpp
    ui/sticker_player.h
    ui/helpers.h
    ui/system_emoji.cpp
    ui/system_emoji.h
    dialogs/selection_bar.cpp
    dialogs/selection_bar.h
    dialogs/search_results.cpp
    dialogs/search_results.h
    dialogs/category_editor.cpp
    dialogs/category_editor.h
    dialogs/dialogs_list.cpp
    dialogs/filter_tabs.cpp
    dialogs/filter_tabs.h
    dialogs/dialogs_list.h
    history/voice_recorder.cpp
    media/audio_output.cpp
    media/audio_output.h
    media/audio_player.cpp
    media/audio_player.h
    media/gif_player.cpp
    media/gif_player.h
    media/playback.cpp
    media/playback.h
    media/speed_menu.cpp
    media/player_bar.cpp
    media/player_bar.h
    media/waveform.cpp
    media/waveform.h
    media/audio_player.cpp
    media/audio_player.h
    media/player_bar.cpp
    media/player_bar.h
    media/waveform.cpp
    media/waveform.h
    history/voice_recorder.h
    history/auto_capitalize.cpp
    history/auto_capitalize.h
    history/draft_highlighter.cpp
    history/draft_highlighter.h
    history/send_files_box.cpp
    history/send_files_box.h
    history/schedule_box.cpp
    history/schedule_box.h
    history/send_files.cpp
    history/send_files.h
    history/emoji_panel.cpp
    history/emoji_panel.h
    history/history_inner.cpp
    history/chat_search_bar.cpp
    history/chat_search_bar.h
    history/history_inner.h
    history/composer_preview.cpp
    history/composer_preview.h
    history/history_widget.cpp
    history/history_widget.h
    history/message_people.cpp
    history/message_people.h
    intro/intro_layout.cpp
    intro/intro_layout.h
    intro/category_preview.cpp
    intro/category_preview.h
    intro/intro_widget.cpp
    intro/app_icon_cards.cpp
    intro/app_icon_cards.h
    intro/menu_card.cpp
    intro/menu_card.h
    intro/notification_preview.cpp
    intro/notification_preview.h
    intro/intro_widget.h
    intro/phone_number.cpp
    intro/phone_number.h
    window/auto_download.cpp
    window/auto_download.h
    window/background.cpp
    window/background.h
    window/info_box.cpp
    window/group_boxes.cpp
    window/blocked_box.cpp
    window/communities_box.cpp
    window/communities_box.h
    window/communities_list.cpp
    window/communities_data.cpp
    window/communities_data.h
    window/communities_model.cpp
    window/communities_model.h
    window/communities_layout.cpp
    window/communities_layout.h
    window/community_joins.cpp
    window/community_joins.h
    window/community_overview.cpp
    window/community_overview.h
    window/community_group_preview.cpp
    window/community_group_preview.h
    window/communities_list.h
    window/join_requests_box.cpp
    window/status_board.cpp
    window/status_board.h
    window/status_box.cpp
    window/status_layout.cpp
    window/photo_view.cpp
    window/sound.cpp
    window/main_menu.cpp
    window/main_menu.h
    window/seasonal.cpp
    window/seasonal.h
    ui/effects/live_layer.cpp
    ui/effects/live_layer.h
    ui/effects/snowflakes.cpp
    ui/effects/snowflakes.h
    ui/effects/festive_fall.cpp
    ui/effects/festive_fall.h
    ui/effects/fireworks_animation.cpp
    ui/effects/fireworks_animation.h
    ui/effects/fireworks_bursts.cpp
    ui/effects/fireworks_bursts.h
    ui/effects/drifting_particles.cpp
    ui/effects/drifting_particles.h
    ui/effects/seasonal_effect.cpp
    ui/effects/seasonal_effect.h
    ui/effects/festive_icons.cpp
    ui/effects/festive_icons.h
    window/call_panel.cpp
    window/call_panel.h
    window/sound.h
    window/account_boxes.cpp
    window/account_boxes.h
    window/shared_media_box.cpp
    window/shared_media_box.h
    window/shared_media/shared_media_grid_zoom.cpp
    window/shared_media/shared_media_grid_zoom.h
    window/shared_media/shared_media_item_layout.cpp
    window/shared_media/shared_media_item_layout.h
    window/shared_media/shared_media_list_section.cpp
    window/shared_media/shared_media_list_section.h
    window/shared_media/shared_media_list_widget.cpp
    window/shared_media/shared_media_provider.cpp
    window/shared_media/shared_media_provider.h
    window/shared_media/shared_media_types.h
    window/shared_media/shared_media_widget.cpp
    window/shared_media/shared_media_widget.h
    window/blocked_box.h
    window/join_requests_box.h
    window/status_box.h
    window/status_layout.h
    window/photo_view.h
    window/group_boxes.h
    window/confirm_box.cpp
    window/confirm_box.h
    window/message_info_box.cpp
    window/message_info_box.h
    window/poll_box.cpp
    window/poll_box.h
    window/event_box.cpp
    window/event_box.h
    window/link_preview.cpp
    window/link_preview.h
    window/info_box.h
    window/notifications.cpp
    window/notifications.h
    window/chat_notifications_box.cpp
    window/chat_notifications_box.h
    window/chat_privacy_box.cpp
    window/chat_privacy_box.h
    window/translation.cpp
    window/translation.h
    window/translation_format.cpp
    window/settings_box.cpp
    window/update_checker.cpp
    window/update_checker.h
    window/update_progress.cpp
    window/update_progress.h
    window/settings_box.h
    settings/settings_page.cpp
    settings/settings_page.h
    settings/settings_preferences.cpp
    settings/settings_preferences.h
    settings/settings_registry.cpp
    settings/settings_registry.h
    settings/settings_search.cpp
    settings/settings_search.h
    settings/widgets/camera_preview.cpp
    settings/widgets/camera_preview.h
    settings/widgets/device_chooser_box.cpp
    settings/widgets/device_chooser_box.h
    settings/widgets/microphone_test.cpp
    settings/widgets/microphone_test.h
    settings/widgets/settings_previews.cpp
    settings/widgets/settings_previews.h
    settings/widgets/sound_pack_selector.cpp
    settings/widgets/sound_pack_selector.h
    settings/widgets/storage_chart.cpp
    settings/widgets/storage_chart.h
    settings/widgets/theme_preview.cpp
    settings/widgets/theme_preview.h
    settings/sections/settings_about.cpp
    settings/sections/settings_advanced.cpp
    settings/sections/settings_appearance.cpp
    settings/sections/settings_background.cpp
    settings/sections/settings_chat.cpp
    settings/sections/settings_devices.cpp
    settings/sections/settings_main.cpp
    settings/sections/settings_notifications.cpp
    settings/sections/settings_performance.cpp
    settings/sections/settings_privacy.cpp
    settings/sections/settings_seasonal.cpp
    settings/sections/settings_sounds.cpp
    settings/sections/settings_storage.cpp
    settings/sections/settings_themes.cpp
    window/calls_box.cpp
    window/calls_box.h
    window/starred_box.cpp
    window/starred_box.h
    window/theme.cpp
    window/theme.h
    window/tray.cpp
    window/tray.h
    window/user_verify.cpp
    window/user_verify.h
    window/window_placement.cpp
    window/window_placement.h
    window/forward_box.cpp
    window/feedback.cpp
    window/feedback.h
    window/media_view.cpp
    window/media_view.h
    window/viewer_helpers.cpp
    window/viewer_helpers.h
    window/video_pip.cpp
    window/video_pip.h
    window/forward_box.h
    window/main_menu_items.cpp
    window/main_menu_items.h
    window/main_window.cpp
    window/notification_card.cpp
    window/notification_card.h
    window/notification_content.cpp
    window/notification_content.h
    window/main_window.h
    whatagram.style
)

target_include_directories(Whatagram PRIVATE ${src_loc})
target_precompile_headers(Whatagram PRIVATE ${submodules_loc}/lib_ui/ui/ui_pch.h)

# Voice/video playback (FFmpeg backend: Opus voice notes, H.264 video).
find_package(Qt6 COMPONENTS Multimedia MultimediaWidgets Network REQUIRED)
# Voice notes are encoded to Opus-in-Ogg ourselves (vcpkg).
find_package(Opus CONFIG REQUIRED)
find_package(Ogg CONFIG REQUIRED)
# WhatsApp's Lottie stickers (tdesktop's renderer).
find_package(RapidJSON CONFIG REQUIRED) # rlottie links it
find_package(rlottie CONFIG REQUIRED)

target_link_libraries(Whatagram
PRIVATE
    desktop-app::lib_ui
    desktop-app::lib_qr
    whatagram::ffi
    Qt6::Multimedia
    Qt6::MultimediaWidgets
    Qt6::Network
    Opus::opus
    Ogg::ogg
    rlottie::rlottie
    Qt6::CorePrivate
)
if (WIN32)
    # Windows Hello (window/user_verify.cpp) through C++/WinRT.
    target_link_libraries(Whatagram PRIVATE WindowsApp elscore)
endif()

qt_add_resources(Whatagram "whatagram_app_icon"
    PREFIX "/app"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/Resources"
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/Resources/whatagram.ico"
)

# The tray's own icon (the plane alone, for tray sizes), at :/app/tray/.
qt_add_resources(Whatagram "whatagram_tray_icon"
    PREFIX "/app"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/Resources"
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/Resources/tray/whatagram_tray.ico"
)

# The original kawaii icon, an option in Settings, at :/app/kawaii/.
qt_add_resources(Whatagram "whatagram_kawaii_icons"
    PREFIX "/app"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/Resources"
    FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/Resources/kawaii/whatagram.ico"
        "${CMAKE_CURRENT_SOURCE_DIR}/Resources/kawaii/whatagram_tray.ico"
)

# Seasonal icon variants (Phase 10G): Resources/seasonal/whatagram_<season>.ico,
# served at :/app/seasonal/. Any that are missing fall back to the standard
# icon at run time, so the set can grow without code changes.
file(GLOB _whatagram_seasonal_icons CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Resources/seasonal/*.ico")
if (_whatagram_seasonal_icons)
    qt_add_resources(Whatagram "whatagram_seasonal_icons"
        PREFIX "/app"
        BASE "${CMAKE_CURRENT_SOURCE_DIR}/Resources"
        FILES ${_whatagram_seasonal_icons}
    )
endif()

# Festive main-menu icon packs (Telegram Android drawer icons and Whatagram
# variants, tools/festive-menu-icons.py), served at :/menu_icons/seasonal/.
file(GLOB_RECURSE _whatagram_festive_menu_icons CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Resources/icons/seasonal/*.png")
qt_add_resources(Whatagram "whatagram_festive_menu_icons"
    PREFIX "/menu_icons"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/Resources/icons"
    FILES ${_whatagram_festive_menu_icons}
)

qt_add_resources(Whatagram "whatagram_themes"
    PREFIX "/themes"
    BASE "${CMAKE_SOURCE_DIR}/third_party/Resources/themes"
    FILES "${CMAKE_SOURCE_DIR}/third_party/Resources/themes/night.tdesktop-theme-colors"
)

qt_add_resources(Whatagram "whatagram_images"
    PREFIX "/images"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/Resources/images"
    FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/Resources/images/message-layout-telegram.png"
        "${CMAKE_CURRENT_SOURCE_DIR}/Resources/images/message-layout-whatsapp.png"
)

# Legacy sounds retained for backward compatibility (Pidgin migration).
qt_add_resources(Whatagram "whatagram_sounds"
    PREFIX "/sounds"
    BASE "${CMAKE_SOURCE_DIR}/third_party/Resources/sounds"
    FILES
        "${CMAKE_SOURCE_DIR}/third_party/Resources/sounds/pidgin_receive.wav"
        "${CMAKE_SOURCE_DIR}/third_party/Resources/sounds/pidgin_alert.wav"
)

set(_whatagram_pack_sounds
    "${CMAKE_CURRENT_SOURCE_DIR}/Resources/sounds/telegram/message_incoming.wav"
    "${CMAKE_CURRENT_SOURCE_DIR}/Resources/sounds/telegram/call_incoming.wav"
    "${CMAKE_CURRENT_SOURCE_DIR}/Resources/sounds/telegram/call_ringback.wav"
    "${CMAKE_CURRENT_SOURCE_DIR}/Resources/sounds/telegram/call_busy.wav"
    "${CMAKE_CURRENT_SOURCE_DIR}/Resources/sounds/telegram/call_connected.wav"
    "${CMAKE_CURRENT_SOURCE_DIR}/Resources/sounds/telegram/call_ended.wav"
    "${CMAKE_CURRENT_SOURCE_DIR}/Resources/sounds/whatagram-day/message_incoming.wav"
    "${CMAKE_CURRENT_SOURCE_DIR}/Resources/sounds/whatagram-day/call_incoming.wav"
    "${CMAKE_CURRENT_SOURCE_DIR}/Resources/sounds/whatagram-day/call_ringback.wav"
    "${CMAKE_CURRENT_SOURCE_DIR}/Resources/sounds/whatagram-day/call_busy.wav"
    "${CMAKE_CURRENT_SOURCE_DIR}/Resources/sounds/whatagram-day/call_connected.wav"
    "${CMAKE_CURRENT_SOURCE_DIR}/Resources/sounds/whatagram-day/call_ended.wav"
    "${CMAKE_CURRENT_SOURCE_DIR}/Resources/sounds/whatagram-night/message_incoming.wav"
    "${CMAKE_CURRENT_SOURCE_DIR}/Resources/sounds/whatagram-night/call_incoming.wav"
    "${CMAKE_CURRENT_SOURCE_DIR}/Resources/sounds/whatagram-night/call_ringback.wav"
    "${CMAKE_CURRENT_SOURCE_DIR}/Resources/sounds/whatagram-night/call_busy.wav"
    "${CMAKE_CURRENT_SOURCE_DIR}/Resources/sounds/whatagram-night/call_connected.wav"
    "${CMAKE_CURRENT_SOURCE_DIR}/Resources/sounds/whatagram-night/call_ended.wav"
)

qt_add_resources(Whatagram "whatagram_user_sounds"
    PREFIX "/sounds"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/Resources/sounds"
    FILES ${_whatagram_pack_sounds}
)

set_property(DIRECTORY ${CMAKE_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT Whatagram)

if (WIN32)
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    set(_provenance_script "${CMAKE_SOURCE_DIR}/tools/build-provenance.py")
    set(_provenance_inputs "${CMAKE_CURRENT_BINARY_DIR}/provenance/$<CONFIG>.json")
    add_custom_target(whatagram_build_inputs
        COMMAND "${Python3_EXECUTABLE}" "${_provenance_script}" snapshot
                --root "${CMAKE_SOURCE_DIR}" --snapshot "${_provenance_inputs}"
                --rustc "${Rust_COMPILER_CACHED}" --cargo "${Rust_CARGO_CACHED}"
                --vcpkg "${VCPKG_INSTALLED_DIR}" --triplet "${VCPKG_TARGET_TRIPLET}"
                --version "${PROJECT_VERSION}" --config "$<CONFIG>"
                --tool "cmake=${CMAKE_VERSION}" --tool "c=${CMAKE_C_COMPILER_ID} ${CMAKE_C_COMPILER_VERSION}"
                --tool "cxx=${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}"
                --tool "msvc_toolset=${MSVC_TOOLSET_VERSION}" --tool "windows_sdk=${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}"
                --tool "qt=${Qt6_VERSION}" --tool "openssl=${OPENSSL_VERSION}"
        VERBATIM
    )
    add_dependencies(Whatagram whatagram_build_inputs)
    if (TARGET cargo-prebuild_tz_ffi)
        add_dependencies(cargo-prebuild_tz_ffi whatagram_build_inputs)
    endif()
    target_link_options(Whatagram PRIVATE "/PDBALTPATH:Whatagram.pdb")
    get_target_property(_qmake Qt6::qmake IMPORTED_LOCATION)
    get_filename_component(_qt_bin "${_qmake}" DIRECTORY)
    add_custom_command(TARGET Whatagram POST_BUILD
        COMMAND "${_qt_bin}/windeployqt.exe" --no-translations --no-system-d3d-compiler
                --no-opengl-sw --no-compiler-runtime "$<TARGET_FILE:Whatagram>"
        COMMAND "${Python3_EXECUTABLE}" "${_provenance_script}" finalize --root "${CMAKE_SOURCE_DIR}"
                --snapshot "${_provenance_inputs}" --executable "$<TARGET_FILE:Whatagram>"
        COMMENT "Deploy Whatagram and record release provenance"
        VERBATIM
    )
endif()

find_package(Qt6 COMPONENTS Test REQUIRED)
add_executable(WhatagramTests
    SourceFiles/core/application.cpp
    SourceFiles/core/application.h
    SourceFiles/window/link_preview.cpp
    SourceFiles/window/link_preview.h
    SourceFiles/history/composer_preview.cpp
    SourceFiles/history/composer_preview.h
    Tests/link_preview_tests.cpp
)
init_target(WhatagramTests)
set_target_properties(WhatagramTests PROPERTIES AUTOMOC ON)
target_include_directories(WhatagramTests PRIVATE ${src_loc})
target_precompile_headers(WhatagramTests PRIVATE ${submodules_loc}/lib_ui/ui/ui_pch.h)
target_link_libraries(WhatagramTests
PRIVATE
    desktop-app::lib_ui
    Qt6::Network
    Qt6::Test
)
if (WIN32)
    add_custom_command(TARGET WhatagramTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:WhatagramTests> $<TARGET_FILE_DIR:WhatagramTests>
        COMMAND_EXPAND_LISTS
    )
endif()
add_test(NAME LinkPreviewTests COMMAND WhatagramTests)

add_executable(WhatagramPlaybackTests
    SourceFiles/media/playback.cpp
    SourceFiles/media/playback.h
    Tests/playback_tests.cpp
)
init_target(WhatagramPlaybackTests)
set_target_properties(WhatagramPlaybackTests PROPERTIES AUTOMOC ON)
target_include_directories(WhatagramPlaybackTests PRIVATE ${src_loc})
target_precompile_headers(WhatagramPlaybackTests PRIVATE ${submodules_loc}/lib_ui/ui/ui_pch.h)
target_link_libraries(WhatagramPlaybackTests
PRIVATE
    desktop-app::lib_ui
    Qt6::Multimedia
    Qt6::Test
)
if (WIN32)
    add_custom_command(TARGET WhatagramPlaybackTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:WhatagramPlaybackTests> $<TARGET_FILE_DIR:WhatagramPlaybackTests>
        COMMAND_EXPAND_LISTS
    )
endif()
add_test(NAME PlaybackTests COMMAND WhatagramPlaybackTests)

add_executable(WhatagramSoundTests
    SourceFiles/core/application.cpp
    SourceFiles/core/application.h
    SourceFiles/media/audio_output.cpp
    SourceFiles/media/audio_output.h
    SourceFiles/window/sound.cpp
    SourceFiles/window/sound.h
    Tests/sound_tests.cpp
)
qt_add_resources(WhatagramSoundTests "whatagram_test_sounds"
    PREFIX "/sounds"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/Resources/sounds"
    FILES ${_whatagram_pack_sounds}
)
qt_add_resources(WhatagramSoundTests "whatagram_test_legacy_sounds"
    PREFIX "/sounds"
    BASE "${CMAKE_SOURCE_DIR}/third_party/Resources/sounds"
    FILES
        "${CMAKE_SOURCE_DIR}/third_party/Resources/sounds/pidgin_receive.wav"
        "${CMAKE_SOURCE_DIR}/third_party/Resources/sounds/pidgin_alert.wav"
)
init_target(WhatagramSoundTests)
set_target_properties(WhatagramSoundTests PROPERTIES AUTOMOC ON)
target_include_directories(WhatagramSoundTests PRIVATE ${src_loc})
target_precompile_headers(WhatagramSoundTests PRIVATE ${submodules_loc}/lib_ui/ui/ui_pch.h)
target_link_libraries(WhatagramSoundTests
PRIVATE
    desktop-app::lib_ui
    Qt6::Multimedia
    Qt6::Test
)
if (WIN32)
    add_custom_command(TARGET WhatagramSoundTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:WhatagramSoundTests> $<TARGET_FILE_DIR:WhatagramSoundTests>
        COMMAND_EXPAND_LISTS
    )
endif()
add_test(NAME SoundTests COMMAND WhatagramSoundTests)

# ZF1: the WHATAGRAM_PERF probe's stall and drain statistics.
add_executable(WhatagramPerfTests
    SourceFiles/perf/perf_probe.cpp
    SourceFiles/perf/perf_probe.h
    Tests/perf_tests.cpp
)
init_target(WhatagramPerfTests)
set_target_properties(WhatagramPerfTests PROPERTIES AUTOMOC ON)
target_include_directories(WhatagramPerfTests PRIVATE ${src_loc})
target_link_libraries(WhatagramPerfTests
PRIVATE
    Qt6::Core
    Qt6::Test
)
if (WIN32)
    add_custom_command(TARGET WhatagramPerfTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:WhatagramPerfTests> $<TARGET_FILE_DIR:WhatagramPerfTests>
        COMMAND_EXPAND_LISTS
    )
endif()
add_test(NAME PerfTests COMMAND WhatagramPerfTests)

add_executable(WhatagramFeedbackTests
    SourceFiles/core/application.cpp
    SourceFiles/core/application.h
    SourceFiles/window/feedback.cpp
    SourceFiles/window/feedback.h
    Tests/feedback_tests.cpp
)
init_target(WhatagramFeedbackTests)
set_target_properties(WhatagramFeedbackTests PROPERTIES AUTOMOC ON)
target_include_directories(WhatagramFeedbackTests PRIVATE ${src_loc})
target_precompile_headers(WhatagramFeedbackTests PRIVATE ${submodules_loc}/lib_ui/ui/ui_pch.h)
target_link_libraries(WhatagramFeedbackTests
PRIVATE
    desktop-app::lib_ui
    Qt6::Test
)
if (WIN32)
    add_custom_command(TARGET WhatagramFeedbackTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:WhatagramFeedbackTests> $<TARGET_FILE_DIR:WhatagramFeedbackTests>
        COMMAND_EXPAND_LISTS
    )
endif()
add_test(NAME FeedbackTests COMMAND WhatagramFeedbackTests)

add_executable(WhatagramIdentityTests
    SourceFiles/ui/fallback_title.cpp
    SourceFiles/ui/fallback_title.h
    SourceFiles/ui/official_avatar.cpp
    SourceFiles/ui/official_avatar.h
    SourceFiles/ui/text_match.cpp
    SourceFiles/ui/text_match.h
    Tests/identity_tests.cpp
)
init_target(WhatagramIdentityTests)
set_target_properties(WhatagramIdentityTests PROPERTIES AUTOMOC ON)
target_include_directories(WhatagramIdentityTests PRIVATE ${src_loc})
target_link_libraries(WhatagramIdentityTests
PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Test
)
if (WIN32)
    add_custom_command(TARGET WhatagramIdentityTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:WhatagramIdentityTests> $<TARGET_FILE_DIR:WhatagramIdentityTests>
        COMMAND_EXPAND_LISTS
    )
endif()
add_test(NAME IdentityTests COMMAND WhatagramIdentityTests)

add_executable(WhatagramMessagePeopleTests
    SourceFiles/history/message_people.cpp
    SourceFiles/history/message_people.h
    Tests/message_people_tests.cpp
)
init_target(WhatagramMessagePeopleTests)
set_target_properties(WhatagramMessagePeopleTests PROPERTIES AUTOMOC ON)
target_include_directories(WhatagramMessagePeopleTests PRIVATE ${src_loc})
target_link_libraries(WhatagramMessagePeopleTests
PRIVATE
    Qt6::Core
    Qt6::Test
)
if (WIN32)
    add_custom_command(TARGET WhatagramMessagePeopleTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:WhatagramMessagePeopleTests> $<TARGET_FILE_DIR:WhatagramMessagePeopleTests>
        COMMAND_EXPAND_LISTS
    )
endif()
add_test(NAME MessagePeopleTests COMMAND WhatagramMessagePeopleTests)

add_executable(WhatagramStatusLayoutTests
    SourceFiles/window/status_layout.cpp
    SourceFiles/window/status_layout.h
    Tests/status_layout_tests.cpp
)
init_target(WhatagramStatusLayoutTests)
set_target_properties(WhatagramStatusLayoutTests PROPERTIES AUTOMOC ON)
target_include_directories(WhatagramStatusLayoutTests PRIVATE ${src_loc})
target_link_libraries(WhatagramStatusLayoutTests
PRIVATE
    Qt6::Core
    Qt6::Test
)
if (WIN32)
    add_custom_command(TARGET WhatagramStatusLayoutTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:WhatagramStatusLayoutTests> $<TARGET_FILE_DIR:WhatagramStatusLayoutTests>
        COMMAND_EXPAND_LISTS
    )
endif()
add_test(NAME StatusLayoutTests COMMAND WhatagramStatusLayoutTests)

add_executable(WhatagramImageCacheTests
    SourceFiles/bridge/event_coalescing.h
    SourceFiles/ui/image_cache.h
    SourceFiles/ui/preview_decode.cpp
    SourceFiles/ui/preview_decode.h
    SourceFiles/ui/thumbnail_blur.cpp
    SourceFiles/ui/thumbnail_blur.h
    SourceFiles/ui/userpic_loader.cpp
    SourceFiles/ui/userpic_loader.h
    Tests/image_cache_tests.cpp
)
init_target(WhatagramImageCacheTests)
set_target_properties(WhatagramImageCacheTests PROPERTIES AUTOMOC ON)
target_include_directories(WhatagramImageCacheTests PRIVATE ${src_loc})
target_link_libraries(WhatagramImageCacheTests
PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Test
)
if (WIN32)
    add_custom_command(TARGET WhatagramImageCacheTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:WhatagramImageCacheTests> $<TARGET_FILE_DIR:WhatagramImageCacheTests>
        COMMAND_EXPAND_LISTS
    )
endif()
add_test(NAME ImageCacheTests COMMAND WhatagramImageCacheTests)

add_executable(WhatagramCommunitiesStateTests
    SourceFiles/ui/communities_state.cpp
    SourceFiles/ui/communities_state.h
    SourceFiles/window/communities_model.cpp
    SourceFiles/window/communities_model.h
    SourceFiles/window/communities_layout.cpp
    SourceFiles/window/communities_layout.h
    Tests/communities_state_tests.cpp
)
init_target(WhatagramCommunitiesStateTests)
set_target_properties(WhatagramCommunitiesStateTests PROPERTIES AUTOMOC ON)
target_include_directories(WhatagramCommunitiesStateTests PRIVATE ${src_loc})
target_link_libraries(WhatagramCommunitiesStateTests
PRIVATE
    Qt6::Core
    Qt6::Test
)
if (WIN32)
    add_custom_command(TARGET WhatagramCommunitiesStateTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:WhatagramCommunitiesStateTests> $<TARGET_FILE_DIR:WhatagramCommunitiesStateTests>
        COMMAND_EXPAND_LISTS
    )
endif()
add_test(NAME CommunitiesStateTests COMMAND WhatagramCommunitiesStateTests)

add_executable(WhatagramAutoCapitalizeTests
    SourceFiles/history/auto_capitalize.cpp
    SourceFiles/history/auto_capitalize.h
    Tests/auto_capitalize_tests.cpp
)
init_target(WhatagramAutoCapitalizeTests)
set_target_properties(WhatagramAutoCapitalizeTests PROPERTIES AUTOMOC ON)
target_include_directories(WhatagramAutoCapitalizeTests PRIVATE ${src_loc})
target_precompile_headers(WhatagramAutoCapitalizeTests PRIVATE ${submodules_loc}/lib_ui/ui/ui_pch.h)
target_link_libraries(WhatagramAutoCapitalizeTests
PRIVATE
    desktop-app::lib_ui
    Qt6::Test
)
if (WIN32)
    add_custom_command(TARGET WhatagramAutoCapitalizeTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:WhatagramAutoCapitalizeTests> $<TARGET_FILE_DIR:WhatagramAutoCapitalizeTests>
        COMMAND_EXPAND_LISTS
    )
endif()
add_test(NAME AutoCapitalizeTests COMMAND WhatagramAutoCapitalizeTests)

add_executable(WhatagramTranslationTests
    SourceFiles/window/translation_format.cpp
    SourceFiles/window/translation.h
    Tests/translation_tests.cpp
)
init_target(WhatagramTranslationTests)
set_target_properties(WhatagramTranslationTests PROPERTIES AUTOMOC ON)
target_include_directories(WhatagramTranslationTests PRIVATE ${src_loc})
target_precompile_headers(WhatagramTranslationTests PRIVATE ${submodules_loc}/lib_ui/ui/ui_pch.h)
target_link_libraries(WhatagramTranslationTests
PRIVATE
    desktop-app::lib_ui
    Qt6::Test
)
if (WIN32)
    add_custom_command(TARGET WhatagramTranslationTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:WhatagramTranslationTests> $<TARGET_FILE_DIR:WhatagramTranslationTests>
        COMMAND_EXPAND_LISTS
    )
endif()
add_test(NAME TranslationTests COMMAND WhatagramTranslationTests)

add_executable(WhatagramSpellCheckTests
    SourceFiles/ui/spell_check.cpp
    SourceFiles/ui/spell_check.h
    Tests/spell_check_tests.cpp
)
init_target(WhatagramSpellCheckTests)
set_target_properties(WhatagramSpellCheckTests PROPERTIES AUTOMOC ON)
target_include_directories(WhatagramSpellCheckTests PRIVATE ${src_loc})
target_link_libraries(WhatagramSpellCheckTests
PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Test
)
if (WIN32)
    target_link_libraries(WhatagramSpellCheckTests PRIVATE ole32 WindowsApp elscore)
    add_custom_command(TARGET WhatagramSpellCheckTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:WhatagramSpellCheckTests> $<TARGET_FILE_DIR:WhatagramSpellCheckTests>
        COMMAND_EXPAND_LISTS
    )
endif()
# In parts that run at the same time.
foreach (part words checker windows)
    add_test(NAME SpellCheckTests.${part} COMMAND WhatagramSpellCheckTests --part ${part})
    set_tests_properties(SpellCheckTests.${part} PROPERTIES
        TIMEOUT 60
        ENVIRONMENT "QT_ASSUME_STDERR_HAS_CONSOLE=1")
endforeach()
set_tests_properties(AutoCapitalizeTests PROPERTIES ENVIRONMENT
    "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORM_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::QOffscreenIntegrationPlugin>")

add_executable(WhatagramThemeTests
    SourceFiles/core/application.cpp
    SourceFiles/core/application.h
    SourceFiles/ui/box_button.cpp
    SourceFiles/ui/box_button.h
    SourceFiles/window/seasonal.cpp
    SourceFiles/window/seasonal.h
    SourceFiles/window/theme.cpp
    SourceFiles/window/theme.h
    Tests/theme_tests.cpp
)
init_target(WhatagramThemeTests)
generate_styles(WhatagramThemeTests ${src_loc}
    "whatagram.style"
    "${submodules_loc}/lib_ui/ui/colors.palette")
set_target_properties(WhatagramThemeTests PROPERTIES AUTOMOC ON)
target_include_directories(WhatagramThemeTests PRIVATE ${src_loc})
target_precompile_headers(WhatagramThemeTests PRIVATE ${submodules_loc}/lib_ui/ui/ui_pch.h)
target_link_libraries(WhatagramThemeTests
PRIVATE
    desktop-app::lib_ui
    Qt6::Test
)
qt_add_resources(WhatagramThemeTests "whatagram_themes"
    PREFIX "/themes"
    BASE "${CMAKE_SOURCE_DIR}/third_party/Resources/themes"
    FILES "${CMAKE_SOURCE_DIR}/third_party/Resources/themes/night.tdesktop-theme-colors"
)
if (WIN32)
    add_custom_command(TARGET WhatagramThemeTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:WhatagramThemeTests> $<TARGET_FILE_DIR:WhatagramThemeTests>
        COMMAND_EXPAND_LISTS
    )
endif()
add_test(NAME ThemeTests COMMAND WhatagramThemeTests)

add_executable(WhatagramSeasonalTests
    SourceFiles/core/application.cpp
    SourceFiles/core/application.h
    SourceFiles/window/seasonal.cpp
    SourceFiles/window/seasonal.h
    SourceFiles/window/theme.cpp
    SourceFiles/window/theme.h
    SourceFiles/window/tray.cpp
    SourceFiles/window/tray.h
    SourceFiles/ui/effects/live_layer.cpp
    SourceFiles/ui/effects/live_layer.h
    SourceFiles/ui/effects/snowflakes.cpp
    SourceFiles/ui/effects/snowflakes.h
    SourceFiles/ui/effects/festive_fall.cpp
    SourceFiles/ui/effects/festive_fall.h
    SourceFiles/ui/effects/fireworks_animation.cpp
    SourceFiles/ui/effects/fireworks_animation.h
    SourceFiles/ui/effects/fireworks_bursts.cpp
    SourceFiles/ui/effects/fireworks_bursts.h
    SourceFiles/ui/effects/drifting_particles.cpp
    SourceFiles/ui/effects/drifting_particles.h
    SourceFiles/ui/effects/seasonal_effect.cpp
    SourceFiles/ui/effects/seasonal_effect.h
    SourceFiles/ui/effects/festive_icons.cpp
    SourceFiles/ui/effects/festive_icons.h
    Tests/seasonal_tests.cpp
)
qt_add_resources(WhatagramSeasonalTests "seasonal_test_festive_menu_icons"
    PREFIX "/menu_icons"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/Resources/icons"
    FILES ${_whatagram_festive_menu_icons}
)
init_target(WhatagramSeasonalTests)
generate_styles(WhatagramSeasonalTests ${src_loc}
    "whatagram.style"
    "${submodules_loc}/lib_ui/ui/colors.palette")
set_target_properties(WhatagramSeasonalTests PROPERTIES AUTOMOC ON)
target_include_directories(WhatagramSeasonalTests PRIVATE ${src_loc})
target_precompile_headers(WhatagramSeasonalTests PRIVATE ${submodules_loc}/lib_ui/ui/ui_pch.h)
target_link_libraries(WhatagramSeasonalTests
PRIVATE
    desktop-app::lib_ui
    Qt6::Test
)
qt_add_resources(WhatagramSeasonalTests "seasonal_test_icon"
    PREFIX "/app"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/Resources"
    FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/Resources/whatagram.ico"
        "${CMAKE_CURRENT_SOURCE_DIR}/Resources/tray/whatagram_tray.ico"
        "${CMAKE_CURRENT_SOURCE_DIR}/Resources/kawaii/whatagram.ico"
        "${CMAKE_CURRENT_SOURCE_DIR}/Resources/kawaii/whatagram_tray.ico"
)
qt_add_resources(WhatagramSeasonalTests "seasonal_test_themes"
    PREFIX "/themes"
    BASE "${CMAKE_SOURCE_DIR}/third_party/Resources/themes"
    FILES "${CMAKE_SOURCE_DIR}/third_party/Resources/themes/night.tdesktop-theme-colors"
)
if (WIN32)
    add_custom_command(TARGET WhatagramSeasonalTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:WhatagramSeasonalTests> $<TARGET_FILE_DIR:WhatagramSeasonalTests>
        COMMAND_EXPAND_LISTS
    )
endif()
add_test(NAME SeasonalTests COMMAND WhatagramSeasonalTests)
# The suite runs offscreen (no windows pop up). The plugin is taken from
# Qt itself, not copied next to the app: that folder is what ships.
set_tests_properties(SeasonalTests PROPERTIES ENVIRONMENT
    "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORM_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::QOffscreenIntegrationPlugin>")

add_executable(WhatagramSettingsTests
    SourceFiles/core/application.cpp
    SourceFiles/core/application.h
    SourceFiles/settings/settings_page.cpp
    SourceFiles/ui/effects/festive_icons.cpp
    SourceFiles/ui/effects/festive_icons.h
    SourceFiles/settings/settings_page.h
    SourceFiles/settings/settings_preferences.cpp
    SourceFiles/settings/settings_preferences.h
    SourceFiles/settings/settings_registry.cpp
    SourceFiles/settings/settings_registry.h
    SourceFiles/settings/settings_search.cpp
    SourceFiles/settings/settings_search.h
    SourceFiles/settings/widgets/storage_chart.cpp
    SourceFiles/settings/widgets/storage_chart.h
    SourceFiles/settings/widgets/theme_preview.cpp
    SourceFiles/settings/widgets/theme_preview.h
    SourceFiles/ui/fallback_title.cpp
    SourceFiles/ui/fallback_title.h
    SourceFiles/window/seasonal.cpp
    SourceFiles/window/seasonal.h
    SourceFiles/window/theme.cpp
    SourceFiles/window/theme.h
    SourceFiles/window/window_placement.cpp
    SourceFiles/window/window_placement.h
    Tests/settings_tests.cpp
)
init_target(WhatagramSettingsTests)
generate_styles(WhatagramSettingsTests ${src_loc}
    "whatagram.style"
    "${submodules_loc}/lib_ui/ui/colors.palette")
set_target_properties(WhatagramSettingsTests PROPERTIES AUTOMOC ON)
target_include_directories(WhatagramSettingsTests PRIVATE ${src_loc})
target_precompile_headers(WhatagramSettingsTests PRIVATE ${submodules_loc}/lib_ui/ui/ui_pch.h)
target_link_libraries(WhatagramSettingsTests
PRIVATE
    desktop-app::lib_ui
    Qt6::Multimedia
    Qt6::Test
    Qt6::Widgets
)
qt_add_resources(WhatagramSettingsTests "settings_test_themes"
    PREFIX "/themes"
    BASE "${CMAKE_SOURCE_DIR}/third_party/Resources/themes"
    FILES "${CMAKE_SOURCE_DIR}/third_party/Resources/themes/night.tdesktop-theme-colors"
)
if (WIN32)
    add_custom_command(TARGET WhatagramSettingsTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:WhatagramSettingsTests> $<TARGET_FILE_DIR:WhatagramSettingsTests>
        COMMAND_EXPAND_LISTS
    )
endif()
add_test(NAME SettingsTests COMMAND WhatagramSettingsTests)
set_tests_properties(SettingsTests PROPERTIES ENVIRONMENT
    "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORM_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::QOffscreenIntegrationPlugin>")

add_executable(WhatagramWizardTests
    SourceFiles/core/application.cpp
    SourceFiles/core/application.h
    SourceFiles/dialogs/category_editor.cpp
    SourceFiles/dialogs/category_editor.h
    SourceFiles/intro/intro_layout.cpp
    SourceFiles/intro/intro_layout.h
    SourceFiles/intro/phone_number.cpp
    SourceFiles/intro/phone_number.h
    SourceFiles/intro/category_preview.cpp
    SourceFiles/dialogs/filter_tabs.cpp
    SourceFiles/intro/intro_widget.cpp
    SourceFiles/intro/app_icon_cards.cpp
    SourceFiles/intro/menu_card.cpp
    SourceFiles/window/auto_download.cpp
    SourceFiles/intro/notification_preview.cpp
    SourceFiles/window/notification_card.cpp
    SourceFiles/window/notification_content.cpp
    SourceFiles/window/main_menu_items.cpp
    SourceFiles/intro/intro_widget.h
    SourceFiles/settings/settings_page.cpp
    SourceFiles/ui/effects/festive_icons.cpp
    SourceFiles/ui/effects/festive_icons.h
    SourceFiles/settings/settings_page.h
    SourceFiles/settings/settings_preferences.cpp
    SourceFiles/settings/settings_preferences.h
    SourceFiles/settings/settings_registry.cpp
    SourceFiles/settings/settings_registry.h
    SourceFiles/settings/settings_search.cpp
    SourceFiles/settings/settings_search.h
    SourceFiles/settings/widgets/storage_chart.cpp
    SourceFiles/settings/widgets/storage_chart.h
    SourceFiles/settings/widgets/theme_preview.cpp
    SourceFiles/settings/widgets/theme_preview.h
    SourceFiles/ui/fallback_title.cpp
    SourceFiles/ui/fallback_title.h
    SourceFiles/ui/toggle_row.cpp
    SourceFiles/ui/toggle_row.h
    SourceFiles/window/seasonal.cpp
    SourceFiles/window/seasonal.h
    SourceFiles/window/theme.cpp
    SourceFiles/window/theme.h
    Tests/wizard_tests.cpp
)
init_target(WhatagramWizardTests)
generate_styles(WhatagramWizardTests ${src_loc}
    "whatagram.style"
    "${submodules_loc}/lib_ui/ui/colors.palette")
set_target_properties(WhatagramWizardTests PROPERTIES AUTOMOC ON)
target_include_directories(WhatagramWizardTests PRIVATE ${src_loc})
target_precompile_headers(WhatagramWizardTests PRIVATE ${submodules_loc}/lib_ui/ui/ui_pch.h)
target_link_libraries(WhatagramWizardTests
PRIVATE
    desktop-app::lib_qr
    desktop-app::lib_ui
    Qt6::Multimedia
    Qt6::Test
    Qt6::Widgets
)
qt_add_resources(WhatagramWizardTests "wizard_test_themes"
    PREFIX "/themes"
    BASE "${CMAKE_SOURCE_DIR}/third_party/Resources/themes"
    FILES "${CMAKE_SOURCE_DIR}/third_party/Resources/themes/night.tdesktop-theme-colors"
)
if (WIN32)
    add_custom_command(TARGET WhatagramWizardTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:WhatagramWizardTests> $<TARGET_FILE_DIR:WhatagramWizardTests>
        COMMAND_EXPAND_LISTS
    )
endif()
add_test(NAME WizardTests COMMAND WhatagramWizardTests)
set_tests_properties(WizardTests PROPERTIES ENVIRONMENT
    "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORM_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::QOffscreenIntegrationPlugin>")
