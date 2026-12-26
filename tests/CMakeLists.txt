# ==============================================================================
# BubezView Automated Test Suite (Level 1 — Fast, Offline, Headless ctest)
# ==============================================================================

enable_testing()

# ------------------------------------------------------------------------------
# FolderStudioEngine (bubez_folder.so) — Organize Page 0 & Safety Boundary Tests
# ------------------------------------------------------------------------------
set(TEST_FOLDER_STUDIO_SOURCES
    test_folder_studio_engine.cpp
    ${CMAKE_SOURCE_DIR}/src/plugins/folder/folder_studio_engine.cpp
    ${CMAKE_SOURCE_DIR}/src/core/audio/audio_album_auditor.cpp
    ${CMAKE_SOURCE_DIR}/src/core/audio/audio_processor.cpp
    ${CMAKE_SOURCE_DIR}/src/core/audio/equalizer_manager.cpp
    ${CMAKE_SOURCE_DIR}/src/core/services/exif_parser.cpp
    ${CMAKE_SOURCE_DIR}/src/core/services/geo_locator.cpp
    ${CMAKE_SOURCE_DIR}/src/core/services/plugin_manager.cpp
    ${CMAKE_SOURCE_DIR}/src/core/services/theme_manager.cpp
    ${CMAKE_SOURCE_DIR}/src/core/services/update_manager.cpp
    ${CMAKE_SOURCE_DIR}/src/core/system/build_config.cpp
    ${CMAKE_SOURCE_DIR}/src/core/system/package_manager_helper.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/dialogs/frameless_dialog.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/extensions/build_console_dialog.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/extensions/extension_feature_model.cpp
)

if(LIBARCHIVE_FOUND)
    list(APPEND TEST_FOLDER_STUDIO_SOURCES
        ${CMAKE_SOURCE_DIR}/src/viewers/archive/archive_viewer.cpp
    )
endif()

add_executable(test_folder_studio_engine ${TEST_FOLDER_STUDIO_SOURCES})

target_include_directories(test_folder_studio_engine PRIVATE
    ${APP_COMMON_INCLUDES}
    ${CMAKE_SOURCE_DIR}/src/plugins/folder
)

target_link_libraries(test_folder_studio_engine PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Network
    Qt6::Svg
    Qt6::Test
    ${POPPLER_QT6_LIBRARIES}
    ${LIBARCHIVE_LIBRARIES}
)

if(POPPLER_QT6_FOUND)
    target_compile_definitions(test_folder_studio_engine PRIVATE HAVE_POPPLER_QT6)
endif()
if(LIBARCHIVE_FOUND OR STATIC_ARCHIVE)
    target_compile_definitions(test_folder_studio_engine PRIVATE HAVE_LIBARCHIVE)
endif()

add_test(NAME TestFolderStudioEngine COMMAND test_folder_studio_engine)
set_tests_properties(TestFolderStudioEngine PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
)

# ------------------------------------------------------------------------------
# AudioProcessor — Tag Reading, Writing, Cover Art Embedding & Renaming Tests
# ------------------------------------------------------------------------------
add_executable(test_audio_tags
    test_audio_tags.cpp
    ${CMAKE_SOURCE_DIR}/src/core/audio/audio_album_auditor.cpp
    ${CMAKE_SOURCE_DIR}/src/core/audio/audio_processor.cpp
    ${CMAKE_SOURCE_DIR}/src/core/audio/equalizer_manager.cpp
)

target_include_directories(test_audio_tags PRIVATE
    ${APP_COMMON_INCLUDES}
)

target_link_libraries(test_audio_tags PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Test
)

add_test(NAME TestAudioTags COMMAND test_audio_tags)
set_tests_properties(TestAudioTags PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
)
