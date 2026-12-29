# The Ounce2NX settings app (homebrew NRO) on borealis, and a desktop build of
# the same screens for scripted screenshots.
#
#   scripts/build-settings.sh switch    -> build/Ounce2NX.nro (make does this)
#   scripts/build-settings.sh desktop   -> build/settings-desktop/o2n-settings
#
# borealis (xfangfang's fork) is cloned to external/borealis by
# scripts/bootstrap.sh at a fixed commit.
cmake_minimum_required(VERSION 3.20)

get_filename_component(O2N_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(BOREALIS_DIR "${O2N_ROOT}/external/borealis" CACHE PATH "borealis checkout")
set(BOREALIS_LIBRARY "${BOREALIS_DIR}/library")
if(NOT EXISTS "${BOREALIS_LIBRARY}/CMakeLists.txt")
    message(FATAL_ERROR "No borealis at ${BOREALIS_DIR}: run ./scripts/bootstrap.sh")
endif()

if(NOT PLATFORM_DESKTOP AND NOT PLATFORM_SWITCH)
    set(PLATFORM_SWITCH ON CACHE BOOL "build for switch" FORCE)
endif()
if(PLATFORM_SWITCH)
    set(USE_DEKO3D ON CACHE BOOL "Using deko3d instead of OpenGL." FORCE)
else()
    set(USE_SDL2 ON CACHE BOOL "using sdl2" FORCE)
    set(USE_SYSTEM_SDL2 ON CACHE BOOL "system SDL2" FORCE)
endif()
set(USE_SYSTEM_FMT OFF CACHE BOOL "")
set(USE_SYSTEM_TINYXML2 OFF CACHE BOOL "")
set(USE_SYSTEM_TWEENY OFF CACHE BOOL "")
include(CMakeDependentOption)
include(${BOREALIS_LIBRARY}/cmake/commonOption.cmake)
include(${BOREALIS_LIBRARY}/cmake/toolchain.cmake)

project(o2n_settings C CXX)

if(PLATFORM_SWITCH)
    # borealis's toolchain file sets CMAKE_C_FLAGS / CMAKE_CXX_FLAGS as plain
    # variables (two include paths), which hide devkitPro's cached flags:
    # -march, -D__SWITCH__ and -mtp=soft.
    set(CMAKE_C_FLAGS "$CACHE{CMAKE_C_FLAGS} ${CMAKE_C_FLAGS}")
    set(CMAKE_CXX_FLAGS "$CACHE{CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS}")
    # borealis's deko3d renderer includes glm from devkitPro's portlibs: a
    # glm installed for the host does not reach the Switch compiler.
    if(NOT EXISTS "${DEVKITPRO}/portlibs/switch/include/glm/vec2.hpp")
        message(FATAL_ERROR "glm not found under ${DEVKITPRO}/portlibs/switch: "
            "install the devkitPro package switch-glm")
    endif()
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Read at configure time: a change of version.h configures the build again,
# so an old build folder does not keep the old version.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${O2N_ROOT}/include/o2n/version.h")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${O2N_ROOT}/include/o2n/version.h")
file(STRINGS "${O2N_ROOT}/include/o2n/version.h" O2N_VERSION_LINE REGEX "O2N_VERSION")
string(REGEX MATCH "\"([^\"]+)\"" _ "${O2N_VERSION_LINE}")
set(O2N_VERSION "${CMAKE_MATCH_1}")

# --- borealis ---------------------------------------------------------------
if(PLATFORM_DESKTOP)
    set(BRLS_RESOURCES_DIR "${CMAKE_BINARY_DIR}")
endif()
add_subdirectory("${BOREALIS_LIBRARY}" borealis EXCLUDE_FROM_ALL)
# Our notification manager in place of borealis's GPL-3.0 one.
include("${O2N_ROOT}/src/borealis_notify/notification_manager.cmake")

# --- the shared C code (settings, game.ini, dump discovery, file check) ----
add_library(o2n_common STATIC
    ${O2N_ROOT}/src/common/config.c
    ${O2N_ROOT}/src/common/settings_model.c
    ${O2N_ROOT}/src/common/pgate.c
    ${O2N_ROOT}/src/common/upscale.c
    ${O2N_ROOT}/src/common/util.c
    ${O2N_ROOT}/src/common/log.c
    ${O2N_ROOT}/src/common/patch.c
    ${O2N_ROOT}/src/common/peek.c
    ${O2N_ROOT}/src/common/bisect.c
    ${O2N_ROOT}/src/common/dump.c
    ${O2N_ROOT}/src/common/npdm.c
    ${O2N_ROOT}/src/common/remove.c
    ${O2N_ROOT}/src/common/dlc.c
    ${O2N_ROOT}/src/common/content.c
    ${O2N_ROOT}/src/common/settings_start.c
    ${O2N_ROOT}/src/common/codec.c
    ${O2N_ROOT}/src/common/nso.c
    ${O2N_ROOT}/src/common/romfs.c
    ${O2N_ROOT}/src/common/packed.c
    ${O2N_ROOT}/src/common/hbnro.c
    ${O2N_ROOT}/src/common/one_nro.c
    ${O2N_ROOT}/src/common/app_update.c
    ${O2N_ROOT}/src/common/title_update.c
    ${O2N_ROOT}/src/common/keyset.c
    ${O2N_ROOT}/src/common/filecheck.c
    ${O2N_ROOT}/src/common/nsp_install.c
    ${O2N_ROOT}/src/common/nsp_link.c
    ${O2N_ROOT}/src/common/mtp.c)
if(PLATFORM_DESKTOP AND WIN32)
    target_link_libraries(o2n_common PRIVATE ws2_32)
endif()
target_include_directories(o2n_common PUBLIC ${O2N_ROOT}/include)
target_compile_definitions(o2n_common PRIVATE _GNU_SOURCE _FILE_OFFSET_BITS=64)
target_compile_options(o2n_common PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)

# --- resources: romfs on the console, build/resources on the desktop -------
if(PLATFORM_SWITCH)
    set(O2N_RES "${CMAKE_BINARY_DIR}/romfs")
else()
    set(O2N_RES "${CMAKE_BINARY_DIR}/resources")
endif()
set(O2N_RES_STAMP "${CMAKE_BINARY_DIR}/resources.stamp")
set(O2N_I18N_FILE o2n.json)
include(i18n.cmake)
set(O2N_LICENSE_PARTS settings)
if(PLATFORM_DESKTOP AND MINGW)
    list(APPEND O2N_LICENSE_PARTS windows-mingw)
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
file(GLOB O2N_LICENSE_TEXTS CONFIGURE_DEPENDS "${O2N_ROOT}/third_party/licenses/*.txt")
list(APPEND O2N_LICENSE_TEXTS "${O2N_ROOT}/scripts/collect-licenses.py")
set(O2N_RES_COMMANDS
    ${O2N_I18N_COMMANDS}
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${BOREALIS_DIR}/resources/material" "${O2N_RES}/material"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${BOREALIS_DIR}/resources/img/sys" "${O2N_RES}/img/sys"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/res/img" "${O2N_RES}/img"
    # The licences of what the NRO contains, with their index
    # (scripts/collect-licenses.py, docs/licences.md).
    COMMAND "${Python3_EXECUTABLE}" -I "${O2N_ROOT}/scripts/collect-licenses.py" ${O2N_LICENSE_PARTS}
            --out "${O2N_RES}/licenses"
    # What the parts of games are made of now.
    COMMAND "${Python3_EXECUTABLE}" -I "${O2N_ROOT}/scripts/o2n_parts.py"
            "${O2N_RES}/parts.txt")
file(GLOB_RECURSE O2N_OWN_RES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/res/*")
file(GLOB_RECURSE O2N_PARTS_FROM CONFIGURE_DEPENDS "${O2N_ROOT}/games/*")
list(FILTER O2N_PARTS_FROM EXCLUDE REGEX "/local\\.ini$")
list(APPEND O2N_PARTS_FROM "${O2N_ROOT}/scripts/o2n_parts.py" "${O2N_ROOT}/scripts/o2n_profile.py"
    "${O2N_ROOT}/tools/shaders/o2n_shbuild.py" "${O2N_ROOT}/tools/shaders/o2n_inputs.py"
    "${O2N_ROOT}/tools/shaders/o2n_weights.py" "${O2N_ROOT}/tools/shaders/uam/changes.json")
if(PLATFORM_DESKTOP)
    # The console draws with its system fonts; the desktop build ships
    # borealis's.
    list(APPEND O2N_RES_COMMANDS
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${BOREALIS_DIR}/resources/font" "${O2N_RES}/font")
endif()
if(PLATFORM_SWITCH)
    # The runtime and the games' patches that Update title puts into installed
    # titles (title_page.cpp).
    set(O2N_TITLE_FILES "${O2N_ROOT}/build/o2n-game.nso" "${O2N_ROOT}/build/o2n-game.npdm"
        "${O2N_ROOT}/scripts/title-inis.py" "${O2N_ROOT}/scripts/sdftp.py")
    list(APPEND O2N_RES_COMMANDS
        COMMAND ${CMAKE_COMMAND} -E make_directory "${O2N_RES}/title"
        COMMAND ${CMAKE_COMMAND} -E copy "${O2N_ROOT}/build/o2n-game.nso" "${O2N_RES}/title/main"
        COMMAND ${CMAKE_COMMAND} -E copy "${O2N_ROOT}/build/o2n-game.npdm"
                "${O2N_RES}/title/main.npdm"
        COMMAND "${Python3_EXECUTABLE}" -I "${O2N_ROOT}/scripts/title-inis.py"
                "${O2N_RES}/patches")
endif()
add_custom_command(OUTPUT "${O2N_RES_STAMP}"
    ${O2N_RES_COMMANDS}
    COMMAND ${CMAKE_COMMAND} -E touch "${O2N_RES_STAMP}"
    DEPENDS ${O2N_OWN_RES} ${O2N_LICENSE_TEXTS} ${O2N_TRANSLATIONS} ${O2N_TITLE_FILES} ${O2N_PARTS_FROM}
    COMMENT "Assembling the settings app's resources")
add_custom_target(o2n_settings_resources DEPENDS "${O2N_RES_STAMP}")
if(PLATFORM_SWITCH)
    # Borealis's gen_dksh runs at configure time and ignores uam errors.
    # Track each shader so Ninja can restore missing outputs and fail the
    # package build if compilation fails.
    find_program(NX_UAM_EXE NAMES uam HINTS "${DEVKITPRO}/tools/bin" REQUIRED)
    set(O2N_SHADER_DIR "${BOREALIS_LIBRARY}/lib/extern/nanovg/deko3d/shaders")
    set(O2N_DKSH)
    foreach(shader IN ITEMS fill_vsh fill_aa_fsh fill_fsh)
        if(shader STREQUAL "fill_vsh")
            set(stage vert)
        else()
            set(stage frag)
        endif()
        set(source "${O2N_SHADER_DIR}/${shader}.glsl")
        set(output "${O2N_RES}/shaders/${shader}.dksh")
        add_custom_command(OUTPUT "${output}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${O2N_RES}/shaders"
            COMMAND "${NX_UAM_EXE}" -s ${stage} -o "${output}" "${source}"
            DEPENDS "${source}" "${NX_UAM_EXE}"
            VERBATIM)
        list(APPEND O2N_DKSH "${output}")
    endforeach()
endif()

# --- the app ----------------------------------------------------------------
set(O2N_UI_SOURCES
    main.cpp
    i18n.cpp
    kit.cpp
    games.cpp
    parts.cpp
    game_icon.cpp
    home.cpp
    game_tab.cpp
    console_tab.cpp
    remove_page.cpp
    check_page.cpp
    install_page.cpp
    transfer_page.cpp
    update_page.cpp
    title_page.cpp
    keys_page.cpp
    script.cpp)
if(PLATFORM_SWITCH)
    list(APPEND O2N_UI_SOURCES platform_switch.c install_switch.c usb_switch.c net_switch.c
        "${BOREALIS_LIBRARY}/lib/platforms/switch/switch_wrapper.c")
else()
    list(APPEND O2N_UI_SOURCES platform_desktop.c)
endif()
# The network pack version the runtime accepts, for the Frame generation
# row (third_party/limitlessnx).
set(O2N_LFG_CONVERT "${O2N_ROOT}/third_party/limitlessnx/tools/lsfg_convert")
if(EXISTS "${O2N_LFG_CONVERT}/abi.py")
    file(GLOB O2N_LFG_CONVERT_PY CONFIGURE_DEPENDS "${O2N_LFG_CONVERT}/*.py")
    set(O2N_LFG_ABI "${CMAKE_BINARY_DIR}/lfg/limitless_network_abi.h")
    add_custom_command(OUTPUT "${O2N_LFG_ABI}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/lfg"
        COMMAND "${Python3_EXECUTABLE}" -I "${O2N_LFG_CONVERT}/abi.py" --header "${O2N_LFG_ABI}"
        COMMAND ${CMAKE_COMMAND} -E touch "${O2N_LFG_ABI}"
        DEPENDS ${O2N_LFG_CONVERT_PY} VERBATIM)
    list(APPEND O2N_UI_SOURCES "${O2N_LFG_ABI}")
endif()
add_executable(o2n-settings ${O2N_UI_SOURCES})
if(O2N_LFG_ABI)
    target_include_directories(o2n-settings PRIVATE "${CMAKE_BINARY_DIR}/lfg")
    target_compile_definitions(o2n-settings PRIVATE O2N_FG_ABI=1)
endif()
add_dependencies(o2n-settings o2n_settings_resources)
target_compile_definitions(o2n-settings PRIVATE O2N_UI_VERSION="${O2N_VERSION}")
target_compile_options(o2n-settings PRIVATE -ffunction-sections -fdata-sections -Wall
    -Wno-unused-parameter)
target_link_libraries(o2n-settings PRIVATE borealis o2n_common)
if(PLATFORM_DESKTOP)
    target_compile_definitions(o2n-settings PRIVATE O2N_UI_DESKTOP=1)
    if(WIN32)
        set_target_properties(o2n-settings PROPERTIES OUTPUT_NAME Ounce2NX)
        include("${O2N_ROOT}/src/desktop-windows.cmake")
        o2n_desktop_windows(o2n-settings ON)
    endif()
else()
    set(O2N_ICON "${CMAKE_CURRENT_SOURCE_DIR}/icon.jpg")
    add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/Ounce2NX.nro"
        COMMAND ${NX_NACPTOOL_EXE} --create "Ounce2NX settings" "Ounce2NX contributors"
                "${O2N_VERSION}" o2n-settings.nacp
        COMMAND "${Python3_EXECUTABLE}" -I "${O2N_ROOT}/scripts/stamp-nacp.py" "${O2N_ROOT}"
                o2n-settings.nacp
        COMMAND ${NX_ELF2NRO_EXE} o2n-settings.elf Ounce2NX.nro --icon=${O2N_ICON}
                --nacp=o2n-settings.nacp --romfsdir=${O2N_RES}
        DEPENDS o2n-settings "${O2N_RES_STAMP}" "${O2N_ICON}" ${O2N_DKSH}
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        COMMENT "Building Ounce2NX.nro")
    add_custom_target(o2n_settings_nro ALL DEPENDS "${CMAKE_BINARY_DIR}/Ounce2NX.nro")
endif()
