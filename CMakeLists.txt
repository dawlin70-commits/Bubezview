cmake_minimum_required(VERSION 3.16)

# ==============================================================================
# BubezView — Modern Modular Document & Media Viewer
# Root Build System Configuration
# ==============================================================================
project(bubezview VERSION 0.7.1 LANGUAGES CXX)
set(BUBEZVIEW_VERSION_STRING "0.7.1")
add_compile_definitions(BUBEZVIEW_VERSION="${BUBEZVIEW_VERSION_STRING}")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Choose build type" FORCE)
endif()

if(CMAKE_BUILD_TYPE STREQUAL "Release")
    add_compile_definitions(QT_NO_DEBUG_OUTPUT)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-Wall -Wextra -Wpedantic -Wno-unused-parameter -Wno-alloc-size-larger-than -ftls-model=global-dynamic)
    add_link_options(-Wno-alloc-size-larger-than)
endif()

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

# Output all runtime executables directly into the root build directory (build_deb/bubezview)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins")

# -----------------------------------------------------------------------------
# 1. Build Configuration Options
# -----------------------------------------------------------------------------
option(STATIC_PDF "Statically embed and optimize PDF engine (Poppler)" OFF)
option(STATIC_ARCHIVE "Statically embed and optimize Archive engine (LibArchive)" OFF)
option(STATIC_OFFICE "Embed internal Office document parser" OFF)
option(ENABLE_INTERNAL_OFFICE "Enable internal Office document parser (librevenge)" OFF)
option(OPTIMIZE_FOR_NATIVE_CPU "Enable native CPU microarchitecture tuning (-march=native)" ON)

# Modular Edit Studio plugins (.so): disabled by default for fast core builds, compiled on demand
option(BUILD_ALL_PLUGINS "Build all optional Edit Studio .so modules" OFF)
option(BUILD_PLUGIN_FOLDER "Build Folder Studio module (bubez_folder.so)" OFF)
option(BUILD_PLUGIN_PDF "Build PDF Studio module (bubez_pdf.so)" OFF)
option(BUILD_PLUGIN_AUDIO "Build Audio Studio module (bubez_audio.so)" OFF)
option(BUILD_PLUGIN_VIDEO "Build Video Studio module (bubez_video.so)" OFF)
option(BUILD_PLUGIN_IMAGE "Build Image Studio module (bubez_image.so)" OFF)
option(BUILD_PLUGIN_MEDIA "Legacy alias for BUILD_PLUGIN_AUDIO" OFF)

# -----------------------------------------------------------------------------
# 2. Optimization Level & CPU Instruction Tuning
# -----------------------------------------------------------------------------
set(OPTIMIZATION_LEVEL "O3" CACHE STRING "Compiler optimization: O0, O1, O2, or O3")
set(CUSTOM_CXX_FLAGS "" CACHE STRING "Custom compiler flags applied uniformly across all targets")

if(NOT MSVC)
    if(OPTIMIZATION_LEVEL STREQUAL "O3")
        add_compile_options(-O3)
        message(STATUS "Optimization Level: -O3 (Aggressive vectorization & loop unrolling)")
    elseif(OPTIMIZATION_LEVEL STREQUAL "O1")
        add_compile_options(-O1 -g)
        message(STATUS "Optimization Level: -O1 (Fast compilation for active development)")
    elseif(OPTIMIZATION_LEVEL STREQUAL "O0")
        add_compile_options(-O0 -g3 -fno-omit-frame-pointer -fstack-protector-strong)
        add_compile_definitions(_GLIBCXX_ASSERTIONS)
        message(STATUS "Optimization Level: -O0 (No optimization, maximum debuggability & runtime assertions)")
    else()
        add_compile_options(-O2)
        message(STATUS "Optimization Level: -O2 (Balanced)")
    endif()
    add_compile_definitions(BUBEZ_OPT_LEVEL="${OPTIMIZATION_LEVEL}")

    if(CUSTOM_CXX_FLAGS AND NOT CUSTOM_CXX_FLAGS STREQUAL "")
        if(OPTIMIZE_FOR_NATIVE_CPU AND NOT CUSTOM_CXX_FLAGS MATCHES "-march=")
            add_compile_options(-march=native)
        endif()
        separate_arguments(_CUSTOM_FLAGS_LIST NATIVE_COMMAND "${CUSTOM_CXX_FLAGS}")
        if(_CUSTOM_FLAGS_LIST)
            add_compile_options(${_CUSTOM_FLAGS_LIST})
            message(STATUS "Custom Compiler Flags: ${CUSTOM_CXX_FLAGS}")
        endif()
    elseif(OPTIMIZE_FOR_NATIVE_CPU AND OPTIMIZATION_LEVEL STREQUAL "O3")
        # Maximum Power (-O3): native CPU instructions, aggressive loop unrolling, alignment, and low call overhead
        add_compile_options(-march=native -funroll-loops -falign-loops=32 -fno-semantic-interposition -fomit-frame-pointer -pipe)
        message(STATUS "CPU Instruction Tuning (Maximum Power -O3): -march=native -funroll-loops -falign-loops=32 -fno-semantic-interposition -fomit-frame-pointer -pipe")
    elseif(OPTIMIZE_FOR_NATIVE_CPU AND OPTIMIZATION_LEVEL STREQUAL "O2")
        # Responsive (-O2): lean native build for faster startup, lower cache footprint, and lighter compilation
        add_compile_options(-march=native -fno-semantic-interposition -fomit-frame-pointer -pipe)
        message(STATUS "CPU Instruction Tuning (Responsive -O2): -march=native -fno-semantic-interposition -fomit-frame-pointer -pipe")
    endif()
endif()

# Link-Time Optimization (LTO): enabled on both Responsive (-O2) and Maximum Power (-O3)
# for smaller binaries, lower cache footprint, and better runtime efficiency.
if((OPTIMIZATION_LEVEL STREQUAL "O2" OR OPTIMIZATION_LEVEL STREQUAL "O3") AND (NOT CUSTOM_CXX_FLAGS OR CUSTOM_CXX_FLAGS MATCHES "-flto"))
    include(CheckIPOSupported)
    check_ipo_supported(RESULT ipo_supported OUTPUT ipo_error)
    if(ipo_supported)
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
        if(OPTIMIZATION_LEVEL STREQUAL "O3")
            add_compile_options(-fdevirtualize-at-ltrans)
            message(STATUS "IPO / Link-Time Optimization (LTO): ENABLED (Parallel: -flto=auto -fdevirtualize-at-ltrans)")
        else()
            message(STATUS "IPO / Link-Time Optimization (LTO): ENABLED (Parallel: -flto=auto)")
        endif()
        add_link_options("-flto=auto")
    endif()
else()
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION OFF)
endif()

# -----------------------------------------------------------------------------
# 3. Dependencies Discovery
# -----------------------------------------------------------------------------
find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Xml DBus PrintSupport Test Network OpenGL OpenGLWidgets Svg Multimedia MultimediaWidgets)
find_package(PkgConfig REQUIRED)

# Prioritize user-compiled libraries in ~/.local/lib/pkgconfig if present
if(EXISTS "$ENV{HOME}/.local/lib/pkgconfig")
    set(ENV{PKG_CONFIG_PATH} "$ENV{HOME}/.local/lib/pkgconfig:$ENV{HOME}/.local/lib/x86_64-linux-gnu/pkgconfig:$ENV{PKG_CONFIG_PATH}")
endif()

# Core & optional engine packages
pkg_check_modules(LIBARCHIVE libarchive)
if(LIBARCHIVE_FOUND)
    add_compile_definitions(HAVE_LIBARCHIVE)
endif()

if(ENABLE_INTERNAL_OFFICE)
    message(STATUS "Office Engine: Internal fast parser ENABLED (librevenge)")
    pkg_check_modules(LIBREVENGE REQUIRED librevenge-0.0 librevenge-generators-0.0 librevenge-stream-0.0)
    add_compile_definitions(ENABLE_INTERNAL_OFFICE)
else()
    set(LIBREVENGE_INCLUDE_DIRS "")
    set(LIBREVENGE_LIBRARIES "")
    set(LIBREVENGE_CFLAGS_OTHER "")
endif()

pkg_check_modules(LIBQRENCODE libqrencode)
if(LIBQRENCODE_FOUND)
    add_compile_definitions(HAVE_LIBQRENCODE)
endif()

# -----------------------------------------------------------------------------
# 4. Translations (.ts -> .qm) and Global Resources
# -----------------------------------------------------------------------------
find_program(LRELEASE_EXECUTABLE NAMES lrelease lrelease-qt6 PATHS /usr/lib/qt6/bin /usr/bin)
if(LRELEASE_EXECUTABLE)
    file(GLOB TS_FILES "${CMAKE_CURRENT_SOURCE_DIR}/translations/*.ts")
    set(QM_FILES)
    foreach(TS_FILE ${TS_FILES})
        get_filename_component(TS_NAME ${TS_FILE} NAME_WE)
        set(QM_FILE "${CMAKE_CURRENT_SOURCE_DIR}/translations/${TS_NAME}.qm")
        list(APPEND QM_FILES ${QM_FILE})
        add_custom_command(
            OUTPUT ${QM_FILE}
            COMMAND ${LRELEASE_EXECUTABLE} ${TS_FILE} -qm ${QM_FILE}
            DEPENDS ${TS_FILE}
            COMMENT "Compiling translation: ${TS_NAME}.ts -> ${TS_NAME}.qm"
            VERBATIM
        )
    endforeach()
    add_custom_target(compile_translations ALL DEPENDS ${QM_FILES})
endif()

set(BUBEZVIEW_RESOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/resources/translations.qrc
    ${CMAKE_CURRENT_SOURCE_DIR}/resources/icons.qrc
    CACHE INTERNAL "Global application Qt resources"
)

# -----------------------------------------------------------------------------
# 5. Tree Subdirectories (Core, Plugins, Tests)
# -----------------------------------------------------------------------------
add_subdirectory(src)

option(BUILD_TESTS "Build automated test suite" OFF)
if(BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# -----------------------------------------------------------------------------
# 6. Global Desktop Integration Installation Rules
# -----------------------------------------------------------------------------
include(GNUInstallDirs)

# Application Icon (PNG 256x256)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/resources/icons/bubezview.png"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/256x256/apps"
        RENAME "bubezview.png")

# Desktop Entry
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/resources/bubezview.desktop"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/applications")

# Nemo Action Context Menu
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/resources/bubezview.nemo_action"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/nemo/actions")
