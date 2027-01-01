# The Ounce2NX desktop app (borealis on SDL2): Linux, Windows and macOS.
#
#   scripts/build-gui.sh            -> build/gui/ounce2nx-gui (+ resources/, engine/)
#
# It shares the settings app's look (src/settings/kit.*) and its desktop
# script driver (script.*). borealis comes from scripts/fetch-borealis.sh,
# the file pickers from scripts/fetch-pfd.sh, the typeface (IBM Plex) from
# scripts/fetch-fonts.sh. borealis's own fonts are the console's: they do
# not go into this app.
cmake_minimum_required(VERSION 3.20)
project(o2n_gui C CXX)

get_filename_component(O2N_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(BOREALIS_DIR "${O2N_ROOT}/external/borealis" CACHE PATH "borealis checkout")
set(BOREALIS_LIBRARY "${BOREALIS_DIR}/library")
set(PFD_DIR "${O2N_ROOT}/external/portable-file-dialogs" CACHE PATH "portable-file-dialogs")
if(NOT EXISTS "${BOREALIS_LIBRARY}/CMakeLists.txt")
    message(FATAL_ERROR "No borealis at ${BOREALIS_DIR}: run ./scripts/fetch-borealis.sh")
endif()
if(NOT EXISTS "${PFD_DIR}/portable-file-dialogs.h")
    message(FATAL_ERROR "No portable-file-dialogs at ${PFD_DIR}: run ./scripts/fetch-pfd.sh")
endif()
set(O2N_FONTS "${O2N_ROOT}/external/fonts" CACHE PATH "IBM Plex fonts")
if(NOT EXISTS "${O2N_FONTS}/IBMPlexSans-Regular.ttf")
    message(FATAL_ERROR "No fonts at ${O2N_FONTS}: run ./scripts/fetch-fonts.sh")
endif()

# The system's SDL2 on Linux; borealis's own copy elsewhere.
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
    set(O2N_GUI_SYSTEM_SDL2_DEFAULT ON)
else()
    set(O2N_GUI_SYSTEM_SDL2_DEFAULT OFF)
endif()
option(O2N_GUI_SYSTEM_SDL2 "use the system's SDL2" ${O2N_GUI_SYSTEM_SDL2_DEFAULT})
if(NOT O2N_GUI_SYSTEM_SDL2)
    # borealis's own SDL2: without its audio (borealis plays none on the
    # desktop: NullAudioPlayer).
    set(SDL_AUDIO OFF CACHE BOOL "" FORCE)
endif()

# macOS: the oldest one the prebuilt tools run on (scripts/windows/env.sh).
# borealis links CoreWLAN, which its code uses, only when one is set.
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin" AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "oldest macOS" FORCE)
endif()

set(PLATFORM_DESKTOP ON CACHE BOOL "desktop" FORCE)
set(USE_SDL2 ON CACHE BOOL "using sdl2" FORCE)
set(USE_SYSTEM_SDL2 ${O2N_GUI_SYSTEM_SDL2} CACHE BOOL "system SDL2" FORCE)
set(USE_SYSTEM_FMT OFF CACHE BOOL "")
set(USE_SYSTEM_TINYXML2 OFF CACHE BOOL "")
set(USE_SYSTEM_TWEENY OFF CACHE BOOL "")
option(WIN32_TERMINAL "Show a console window on Windows" OFF)
include(CMakeDependentOption)
include(${BOREALIS_LIBRARY}/cmake/commonOption.cmake)
include(${BOREALIS_LIBRARY}/cmake/toolchain.cmake)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Read at configure time: a change of version.h configures the build again,
# so an old build folder does not keep the old version.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${O2N_ROOT}/include/o2n/version.h")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${O2N_ROOT}/include/o2n/version.h")
file(STRINGS "${O2N_ROOT}/include/o2n/version.h" O2N_VERSION_LINE REGEX "O2N_VERSION")
string(REGEX MATCH "\"([^\"]+)\"" _ "${O2N_VERSION_LINE}")
set(O2N_VERSION "${CMAKE_MATCH_1}")

# Resources are read from ./resources/; the app changes to its own folder.
set(BRLS_RESOURCES_DIR ".")
add_subdirectory("${BOREALIS_LIBRARY}" borealis EXCLUDE_FROM_ALL)
# Our notification manager in place of borealis's GPL-3.0 one.
include("${O2N_ROOT}/src/borealis_notify/notification_manager.cmake")
if(APPLE)
    # borealis takes a graphics chip's OpenGL only. A Mac may have none (a
    # virtual machine): macOS's own then draws the window.
    set(O2N_SDL_VIDEO "${BOREALIS_LIBRARY}/lib/platforms/sdl/sdl_video.cpp")
    file(READ "${O2N_SDL_VIDEO}" O2N_SDL_VIDEO_TEXT)
    string(REPLACE "SDL_GL_SetAttribute(SDL_GL_ACCELERATED_VISUAL, 1);" ""
           O2N_SDL_VIDEO_ANY "${O2N_SDL_VIDEO_TEXT}")
    get_target_property(O2N_BRLS_SOURCES borealis SOURCES)
    set(O2N_BRLS_KEPT ${O2N_BRLS_SOURCES})
    list(FILTER O2N_BRLS_KEPT EXCLUDE REGEX "/platforms/sdl/sdl_video\\.cpp$")
    if(O2N_SDL_VIDEO_ANY STREQUAL O2N_SDL_VIDEO_TEXT OR O2N_BRLS_KEPT STREQUAL O2N_BRLS_SOURCES)
        message(FATAL_ERROR "borealis's sdl_video.cpp has changed: src/gui/CMakeLists.txt needs a look")
    endif()
    file(WRITE "${CMAKE_BINARY_DIR}/borealis-any-opengl/sdl_video.cpp" "${O2N_SDL_VIDEO_ANY}")
    set_property(TARGET borealis PROPERTY SOURCES ${O2N_BRLS_KEPT})
    target_sources(borealis PRIVATE "${CMAKE_BINARY_DIR}/borealis-any-opengl/sdl_video.cpp")
endif()

# --- resources next to the executable ---------------------------------------
set(O2N_RES "${CMAKE_BINARY_DIR}/resources")
set(O2N_RES_STAMP "${CMAKE_BINARY_DIR}/resources.stamp")
set(O2N_SETTINGS_SRC "${O2N_ROOT}/src/settings")
set(O2N_I18N_FILE gui.json)
include("${O2N_SETTINGS_SRC}/i18n.cmake")
set(O2N_LICENSE_PARTS gui)
if(MINGW)
    list(APPEND O2N_LICENSE_PARTS windows-mingw)
endif()
if(WIN32 AND NOT O2N_GUI_SYSTEM_SDL2)
    list(APPEND O2N_LICENSE_PARTS bundled-sdl2)
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
file(GLOB O2N_LICENSE_TEXTS CONFIGURE_DEPENDS "${O2N_ROOT}/third_party/licenses/*.txt")
list(APPEND O2N_LICENSE_TEXTS "${O2N_ROOT}/scripts/collect-licenses.py")
add_custom_command(OUTPUT "${O2N_RES_STAMP}"
    ${O2N_I18N_COMMANDS}
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${BOREALIS_DIR}/resources/material" "${O2N_RES}/material"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${BOREALIS_DIR}/resources/img/sys" "${O2N_RES}/img/sys"
    # borealis loads font/font.ttf as its regular face; desk.cpp the others.
    COMMAND ${CMAKE_COMMAND} -E make_directory "${O2N_RES}/font"
    COMMAND ${CMAKE_COMMAND} -E copy "${O2N_FONTS}/IBMPlexSans-Regular.ttf" "${O2N_RES}/font/font.ttf"
    COMMAND ${CMAKE_COMMAND} -E copy "${O2N_FONTS}/IBMPlexSans-SemiBold.ttf" "${O2N_RES}/font/semibold.ttf"
    COMMAND ${CMAKE_COMMAND} -E copy "${O2N_FONTS}/IBMPlexMono-Regular.ttf" "${O2N_RES}/font/mono.ttf"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${O2N_SETTINGS_SRC}/res/img" "${O2N_RES}/img"
    # The licences of what the app contains, with their index
    # (scripts/collect-licenses.py, docs/licences.md). The AppImage adds
    # those of what it carries besides.
    COMMAND "${Python3_EXECUTABLE}" -I "${O2N_ROOT}/scripts/collect-licenses.py" ${O2N_LICENSE_PARTS}
            --out "${O2N_RES}/licenses"
    COMMAND ${CMAKE_COMMAND} -E touch "${O2N_RES_STAMP}"
    DEPENDS "${O2N_SETTINGS_SRC}/res/img/o2n_icon.png" "${O2N_FONTS}/IBMPlexSans-Regular.ttf"
            ${O2N_LICENSE_TEXTS} ${O2N_TRANSLATIONS}
    COMMENT "Assembling the desktop app's resources")
# The download helper: shipped with the app, never taken from a checkout.
set(O2N_FETCH "${CMAKE_BINARY_DIR}/engine/o2n_fetch.py")
add_custom_command(OUTPUT "${O2N_FETCH}"
    COMMAND ${CMAKE_COMMAND} -E copy "${O2N_ROOT}/tools/engine/o2n_fetch.py" "${O2N_FETCH}"
    DEPENDS "${O2N_ROOT}/tools/engine/o2n_fetch.py"
    COMMENT "Copying the download helper")
add_custom_target(o2n_gui_resources DEPENDS "${O2N_RES_STAMP}" "${O2N_FETCH}")

# The mounted SD card editor uses the same INI pair and choices as Settings.
add_library(o2n_settings_model STATIC
    ${O2N_ROOT}/src/common/config.c
    ${O2N_ROOT}/src/common/dump.c
    ${O2N_ROOT}/src/common/settings_model.c
    ${O2N_ROOT}/src/common/pgate.c
    ${O2N_ROOT}/src/common/upscale.c
    ${O2N_ROOT}/src/common/util.c
    ${O2N_ROOT}/src/common/log.c
    ${O2N_ROOT}/src/common/patch.c
    ${O2N_ROOT}/src/common/peek.c
    ${O2N_ROOT}/src/common/bisect.c)
target_include_directories(o2n_settings_model PUBLIC ${O2N_ROOT}/include)
target_compile_features(o2n_settings_model PRIVATE c_std_11)
target_compile_definitions(o2n_settings_model PRIVATE _GNU_SOURCE _FILE_OFFSET_BITS=64)

# --- the app ----------------------------------------------------------------
add_executable(ounce2nx-gui
    main.cpp
    app.cpp
    engine.cpp
    json.cpp
    paths.cpp
    pick.cpp
    proc.cpp
    tasks.cpp
    widgets.cpp
    desk.cpp
    setup_tab.cpp
    games_tab.cpp
    install.cpp
    icon.cpp
    usb_driver.cpp
    usb_access.cpp
    console_tab.cpp
    log_tab.cpp
    settings_tab.cpp
    ${O2N_SETTINGS_SRC}/i18n.cpp
    ${O2N_SETTINGS_SRC}/kit.cpp
    ${O2N_SETTINGS_SRC}/script.cpp)
add_dependencies(ounce2nx-gui o2n_gui_resources)
target_include_directories(ounce2nx-gui PRIVATE ${O2N_SETTINGS_SRC} ${PFD_DIR}
    ${O2N_ROOT}/third_party/stb)
target_compile_definitions(ounce2nx-gui PRIVATE O2N_UI_DESKTOP=1 O2N_UI_VERSION="${O2N_VERSION}")
if(MSVC)
    target_compile_options(ounce2nx-gui PRIVATE /W3 /utf-8)
else()
    target_compile_options(ounce2nx-gui PRIVATE -Wall -Wno-unused-parameter)
endif()
target_link_libraries(ounce2nx-gui PRIVATE borealis o2n_settings_model)
if(WIN32)
    target_link_libraries(ounce2nx-gui PRIVATE ole32 shell32 uuid setupapi cfgmgr32)
    # A Windows program: no console window behind it (SDL's WinMain calls
    # main, main.cpp).
    set_target_properties(ounce2nx-gui PROPERTIES WIN32_EXECUTABLE ON)
    # The manifest every Windows program of Ounce2NX carries
    # (scripts/windows/o2n.manifest): narrow strings in UTF-8, so paths
    # with any characters work. The icon (scripts/windows/make-icon.py) is
    # Explorer's and, through SDL, the window's. The version is what the
    # file's properties and the task manager show.
    enable_language(RC)
    string(REGEX MATCHALL "[0-9]+" O2N_VERSION_PARTS "${O2N_VERSION}.0.0.0")
    list(SUBLIST O2N_VERSION_PARTS 0 4 O2N_VERSION_PARTS)
    list(JOIN O2N_VERSION_PARTS "," O2N_VERSION_NUMBERS)
    configure_file(o2n-gui.rc.in "${CMAKE_CURRENT_BINARY_DIR}/o2n-gui.rc" @ONLY)
    set_property(SOURCE "${CMAKE_CURRENT_BINARY_DIR}/o2n-gui.rc" PROPERTY OBJECT_DEPENDS
                 "${CMAKE_CURRENT_SOURCE_DIR}/ounce2nx.ico;${O2N_ROOT}/scripts/windows/o2n.manifest")
    target_sources(ounce2nx-gui PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/o2n-gui.rc")
    if(MINGW)
        # Static: no MinGW DLL (libstdc++, libgcc, winpthreads) beside it.
        target_link_options(ounce2nx-gui PRIVATE -static)
    endif()
endif()
if(UNIX AND NOT APPLE)
    find_package(Threads REQUIRED)
    target_link_libraries(ounce2nx-gui PRIVATE Threads::Threads)
endif()
