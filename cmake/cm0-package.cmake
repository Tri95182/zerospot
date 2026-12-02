#
# SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
# SPDX-FileCopyrightText: 2026 ZeroSpot contributors
#
# SPDX-License-Identifier: MIT
# Packaging and install layout for CardputerZero Debian builds.

include(GNUInstallDirs)

set(APP_DISPLAY_NAME "ZeroSpot" CACHE STRING "Human-readable application name used by launchers and package filename")
set(APP_DEBIAN_REVISION "rev1" CACHE STRING "Debian package revision/vendor suffix")
set(APP_DEBIAN_ARCHITECTURE "arm64" CACHE STRING "Debian package architecture")
# Deliberately a placeholder: the store rejects packages whose Maintainer is
# still a template/M5Stack identity, so set your own name and email here.
set(APP_MAINTAINER "TODO Your Name <todo@example.invalid>" CACHE STRING "Debian package maintainer")
set(APP_PACKAGE_DESCRIPTION "Standalone Spotify player for CardputerZero" CACHE STRING "Debian package summary")
# Off: the launcher starts the UI. (The optional boot service would run it as root.)
set(APP_INSTALL_SYSTEMD_SERVICE OFF CACHE BOOL "Install a systemd service that starts the UI at boot (runs as root)")

# The go-librespot engine binary bundled into the package (arm64). Build it
# with tools/build-engine.sh; see README "Building the engine".
set(ZEROTUNE_ENGINE_BINARY "${CMAKE_CURRENT_SOURCE_DIR}/third_party/go-librespot/go-librespot"
    CACHE FILEPATH "go-librespot arm64 binary to bundle in the Debian package")
set(ZEROTUNE_REQUIRE_ENGINE OFF CACHE BOOL "Fail packaging when the engine binary is missing")

set(APP_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated/package")
configure_file(
    "${CMAKE_CURRENT_LIST_DIR}/templates/app.desktop.in"
    "${APP_GENERATED_DIR}/${PROJECT_NAME}.desktop"
    @ONLY
)

if(APP_INSTALL_SYSTEMD_SERVICE)
    configure_file(
        "${CMAKE_CURRENT_LIST_DIR}/templates/app.service.in"
        "${APP_GENERATED_DIR}/${PROJECT_NAME}.service"
        @ONLY
    )
endif()

install(TARGETS ${PROJECT_NAME}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/config/zerotune.conf"
    DESTINATION "/etc/zerotune"
)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/packaging/engine.yml"
    DESTINATION "/etc/zerotune"
)

# `zerotune-update`: reinstall the latest build and print a health report.
install(PROGRAMS "${CMAKE_CURRENT_SOURCE_DIR}/tools/install.sh"
    DESTINATION "${CMAKE_INSTALL_BINDIR}"
    RENAME "zerotune-update"
)

# Spotify engine: launcher + bundled go-librespot + systemd unit.
install(PROGRAMS "${CMAKE_CURRENT_SOURCE_DIR}/packaging/zerotune-engine-launch.sh"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/${PROJECT_NAME}"
    RENAME "zerotune-engine-launch"
)
if(EXISTS "${ZEROTUNE_ENGINE_BINARY}")
    message(STATUS "Bundling go-librespot engine: ${ZEROTUNE_ENGINE_BINARY}")
    install(PROGRAMS "${ZEROTUNE_ENGINE_BINARY}"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/${PROJECT_NAME}"
        RENAME "go-librespot"
    )
    get_filename_component(ZEROTUNE_ENGINE_DIR "${ZEROTUNE_ENGINE_BINARY}" DIRECTORY)
    foreach(engine_note IN ITEMS LICENSE VERSION DEPENDS)
        if(EXISTS "${ZEROTUNE_ENGINE_DIR}/${engine_note}")
            install(FILES "${ZEROTUNE_ENGINE_DIR}/${engine_note}"
                DESTINATION "${CMAKE_INSTALL_DOCDIR}"
                RENAME "go-librespot-${engine_note}"
            )
        endif()
    endforeach()
elseif(ZEROTUNE_REQUIRE_ENGINE)
    message(FATAL_ERROR "go-librespot engine not found at ${ZEROTUNE_ENGINE_BINARY}. Run tools/build-engine.sh first.")
elseif(NOT USE_DESKTOP)
    message(WARNING "go-librespot engine not found at ${ZEROTUNE_ENGINE_BINARY}: the package will not "
                    "play music until go-librespot is installed (tools/build-engine.sh).")
endif()
# Spotify Soloist (official playback client): downloaded on the device by
# zerotune-soloist (not redistributable); we ship the launcher, the manager,
# the systemd units and the MIT Pulse-to-ALSA shim it plays through.
install(PROGRAMS "${CMAKE_CURRENT_SOURCE_DIR}/packaging/zerotune-soloist-launch.sh"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/${PROJECT_NAME}"
    RENAME "zerotune-soloist-launch"
)
# Phone setup page for the Soloist API key (zerotune-setup.service).
install(TARGETS zerotune-setup
    RUNTIME DESTINATION "${CMAKE_INSTALL_LIBDIR}/${PROJECT_NAME}"
)
install(PROGRAMS "${CMAKE_CURRENT_SOURCE_DIR}/packaging/zerotune-soloist.sh"
    DESTINATION "${CMAKE_INSTALL_BINDIR}"
    RENAME "zerotune-soloist"
)
set(ZEROTUNE_SOLOIST_SHIM "${CMAKE_CURRENT_SOURCE_DIR}/third_party/soloist-shim/libpulse.so.0"
    CACHE FILEPATH "Pulse-to-ALSA shim (libpulse.so.0) for Spotify Soloist")
if(EXISTS "${ZEROTUNE_SOLOIST_SHIM}")
    message(STATUS "Bundling Soloist ALSA shim: ${ZEROTUNE_SOLOIST_SHIM}")
    install(FILES "${ZEROTUNE_SOLOIST_SHIM}"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/${PROJECT_NAME}/soloist-shim"
    )
    get_filename_component(ZEROTUNE_SHIM_DIR "${ZEROTUNE_SOLOIST_SHIM}" DIRECTORY)
    foreach(shim_note IN ITEMS LICENSE VERSION)
        if(EXISTS "${ZEROTUNE_SHIM_DIR}/${shim_note}")
            install(FILES "${ZEROTUNE_SHIM_DIR}/${shim_note}"
                DESTINATION "${CMAKE_INSTALL_DOCDIR}"
                RENAME "soloist-shim-${shim_note}"
            )
        endif()
    endforeach()
elseif(ZEROTUNE_REQUIRE_ENGINE)
    message(FATAL_ERROR "Soloist shim not found at ${ZEROTUNE_SOLOIST_SHIM}. Run tools/build-engine.sh first.")
endif()
foreach(soloist_unit IN ITEMS zerotune-soloist.service zerotune-soloist-update.service zerotune-soloist-update.timer
                             zerotune-setup.service zerotune-soloist-key.path zerotune-soloist-key.service
                             zerotune-engine-relogin.path zerotune-engine-relogin.service
                             zerotune-soloist-installed.path)
    configure_file(
        "${CMAKE_CURRENT_LIST_DIR}/templates/${soloist_unit}.in"
        "${APP_GENERATED_DIR}/${soloist_unit}"
        @ONLY
    )
    install(FILES "${APP_GENERATED_DIR}/${soloist_unit}"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/systemd/system"
    )
endforeach()

configure_file(
    "${CMAKE_CURRENT_LIST_DIR}/templates/zerotune-engine.service.in"
    "${APP_GENERATED_DIR}/zerotune-engine.service"
    @ONLY
)
install(FILES "${APP_GENERATED_DIR}/zerotune-engine.service"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/systemd/system"
)

install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/assets/audio/"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/${APP_NAME}/audio"
    PATTERN ".DS_Store" EXCLUDE
)
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/${APP_NAME}/fonts"
    PATTERN ".DS_Store" EXCLUDE
)
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/assets/images/"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/${APP_NAME}/images"
    PATTERN ".DS_Store" EXCLUDE
)
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/assets/images/"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/APPLaunch/share/images"
    FILES_MATCHING
    PATTERN "zerotune*.png"
)

install(FILES "${APP_GENERATED_DIR}/${PROJECT_NAME}.desktop"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/APPLaunch/applications"
)

if(APP_INSTALL_SYSTEMD_SERVICE)
    install(FILES "${APP_GENERATED_DIR}/${PROJECT_NAME}.service"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/systemd/system"
    )
endif()

install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/README.md"
    DESTINATION "${CMAKE_INSTALL_DOCDIR}"
)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/LICENSE.txt"
    DESTINATION "${CMAKE_INSTALL_DOCDIR}"
    RENAME "third-party-assets-license.txt"
)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
    DESTINATION "${CMAKE_INSTALL_DOCDIR}"
)

set(CPACK_GENERATOR "DEB")
set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
set(CPACK_OUTPUT_FILE_PREFIX "${CMAKE_CURRENT_SOURCE_DIR}/dist")
set(CPACK_PACKAGE_NAME "${APP_DISPLAY_NAME}")
set(CPACK_PACKAGE_VENDOR "${APP_MAINTAINER}")
set(CPACK_PACKAGE_CONTACT "${APP_MAINTAINER}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "${APP_PACKAGE_DESCRIPTION}")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_FILE_NAME "${APP_DISPLAY_NAME}_${PROJECT_VERSION}_${APP_DEBIAN_REVISION}_${APP_DEBIAN_ARCHITECTURE}")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/LICENSE.txt")

string(TOLOWER "${APP_DISPLAY_NAME}" APP_DEBIAN_PACKAGE_NAME)
string(REGEX REPLACE "[^a-z0-9+.-]" "-" APP_DEBIAN_PACKAGE_NAME "${APP_DEBIAN_PACKAGE_NAME}")
set(CPACK_DEBIAN_PACKAGE_NAME "${APP_DEBIAN_PACKAGE_NAME}")
set(CPACK_DEBIAN_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_DEBIAN_PACKAGE_RELEASE "${APP_DEBIAN_REVISION}")
set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "${APP_DEBIAN_ARCHITECTURE}")
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "${APP_MAINTAINER}")
set(CPACK_DEBIAN_PACKAGE_SECTION "sound")
# curl downloads album covers; Noto CJK renders non-Latin track names.
set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "curl, fonts-noto-cjk")
set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
set(APP_DEBIAN_DEPENDS "libc6, libstdc++6, libgcc-s1, libfreetype6, libpng16-16, libjpeg62-turbo, zlib1g, systemd")
if(FMT_INCLUDE_DIR AND FMT_LIBRARY)
    string(APPEND APP_DEBIAN_DEPENDS ", libfmt10")
endif()
# Shared libraries of the bundled engine (ALSA, FLAC, mpg123, Ogg/Vorbis), as detected
# by tools/build-engine.sh inside Debian trixie.
if(ZEROTUNE_ENGINE_DIR AND EXISTS "${ZEROTUNE_ENGINE_DIR}/DEPENDS")
    file(READ "${ZEROTUNE_ENGINE_DIR}/DEPENDS" ZEROTUNE_ENGINE_DEPENDS)
    string(STRIP "${ZEROTUNE_ENGINE_DEPENDS}" ZEROTUNE_ENGINE_DEPENDS)
    if(ZEROTUNE_ENGINE_DEPENDS)
        string(APPEND APP_DEBIAN_DEPENDS ", ${ZEROTUNE_ENGINE_DEPENDS}")
        message(STATUS "Engine runtime packages: ${ZEROTUNE_ENGINE_DEPENDS}")
    endif()
endif()
set(CPACK_DEBIAN_PACKAGE_DEPENDS "${APP_DEBIAN_DEPENDS}")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS OFF)
set(CPACK_DEBIAN_PACKAGE_CONTROL_STRICT_PERMISSION TRUE)

configure_file(
    "${CMAKE_CURRENT_LIST_DIR}/templates/conffiles.in"
    "${APP_GENERATED_DIR}/conffiles"
    @ONLY
)
foreach(maintainer_script IN ITEMS postinst prerm postrm)
    configure_file(
        "${CMAKE_CURRENT_LIST_DIR}/templates/${maintainer_script}.in"
        "${APP_GENERATED_DIR}/${maintainer_script}"
        @ONLY
        FILE_PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE
    )
endforeach()
set(CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA
    "${APP_GENERATED_DIR}/conffiles"
    "${APP_GENERATED_DIR}/postinst"
    "${APP_GENERATED_DIR}/prerm"
    "${APP_GENERATED_DIR}/postrm"
)

include(CPack)
