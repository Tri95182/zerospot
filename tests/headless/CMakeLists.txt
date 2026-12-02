# SPDX-FileCopyrightText: 2026 ZeroSpot contributors
# SPDX-License-Identifier: MIT
#
# Headless UI harness: builds the real ZeroSpot UI + engine client against
# the *device* LVGL configuration (lv_conf_cm0.h) for the host CPU, renders
# into an off-screen 320x170 buffer and drives it with scripted key presses
# against tools/mock_engine.py, writing PNG frames. No SDL, no device needed.
#
#   cmake -S tests/headless -B build/headless -G Ninja
#   cmake --build build/headless
#   python3 tools/mock_engine.py --port 3999 &
#   ./build/headless/zerospot_headless --port 3999 --out build/frames

cmake_minimum_required(VERSION 3.20)
project(zerospot_headless LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

set(LVGL_DIR "${ROOT}/.cache/lvgl" CACHE PATH "LVGL v9.5.0 checkout")
set(FMT_DIR "${ROOT}/.cache/fmt" CACHE PATH "fmt checkout")

find_package(Freetype REQUIRED)
find_package(PNG REQUIRED)
find_package(Threads REQUIRED)

set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
set(LV_BUILD_CONF_PATH "${ROOT}/src/config/lv_conf.h" CACHE PATH "" FORCE)
add_subdirectory("${LVGL_DIR}" lvgl EXCLUDE_FROM_ALL)
target_compile_definitions(lvgl PUBLIC USE_DESKTOP=0 APP_USE_DRM=0 ZEROSPOT_NO_LIBJPEG=1)
target_include_directories(lvgl PUBLIC ${FREETYPE_INCLUDE_DIRS} ${PNG_INCLUDE_DIRS})
target_link_libraries(lvgl PUBLIC Freetype::Freetype PNG::PNG Threads::Threads)
target_compile_options(lvgl PRIVATE -w)

set(FMT_INSTALL OFF CACHE BOOL "" FORCE)
set(FMT_TEST OFF CACHE BOOL "" FORCE)
add_subdirectory("${FMT_DIR}" fmt EXCLUDE_FROM_ALL)

file(GLOB APP_SOURCES CONFIGURE_DEPENDS
    "${ROOT}/src/spotify/*.cpp"
    "${ROOT}/src/view/*.cpp"
    "${ROOT}/src/view/player/*.cpp"
    "${ROOT}/src/view/widgets/*.cpp"
    "${ROOT}/src/viewmodel/*.cpp"
    "${ROOT}/src/model/*.cpp"
    "${ROOT}/src/reactive/*.cpp"
    "${ROOT}/src/logger/*.cpp"
    "${ROOT}/src/platform/*.cpp"
    "${ROOT}/src/app/asset_manager.cpp"
    "${ROOT}/src/app/application_config.cpp"
)

add_executable(zerospot_headless main.cpp ${APP_SOURCES})
target_include_directories(zerospot_headless PRIVATE
    "${ROOT}/src/app" "${ROOT}/src/spotify" "${ROOT}/src/view" "${ROOT}/src/view/player"
    "${ROOT}/src/view/widgets" "${ROOT}/src/viewmodel" "${ROOT}/src/model"
    "${ROOT}/src/reactive" "${ROOT}/src/logger" "${ROOT}/src/platform" "${ROOT}/src/setup")
target_compile_definitions(zerospot_headless PRIVATE
    ZEROSPOT_TESTING=1
    APP_NAME="zerospot"
    APP_CMAKE_ASSETS_ROOT=""
    APP_SOURCE_ASSETS_ROOT="${ROOT}/assets"
    APP_KEY_INPUT_DEVICE=""
    APP_FRAMEBUFFER_DEVICE="/dev/null"
    APP_DRM_DEVICE=""
    APP_DRM_CONNECTOR_ID=-1)
target_compile_options(zerospot_headless PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
target_link_libraries(zerospot_headless PRIVATE lvgl fmt::fmt PNG::PNG Threads::Threads)
