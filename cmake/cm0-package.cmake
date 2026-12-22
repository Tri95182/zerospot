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
set(APP_MAINTAINER "Tri95182 <Tri95182@users.noreply.github.com>" CACHE STRING "Debian package maintainer")
set(APP_PACKAGE_DESCRIPTION "Standalone Spotify player for CardputerZero" CACHE STRING "Debian package summary")
# Off: the launcher starts the UI. (The optional boot service would run it as root.)
# No option to start the UI from a system service: that would run it as
# root. The launcher starts it as the logged-in user.
if(APP_INSTALL_SYSTEMD_SERVICE)
    message(FATAL_ERROR "APP_INSTALL_SYSTEMD_SERVICE was removed: ZeroSpot never runs as root")
endif()

# The go-librespot engine binary bundled into the package (arm64). Build it
# with tools/build-engine.sh; see README "Building the engine".
set(ZEROSPOT_ENGINE_BINARY "${CMAKE_CURRENT_SOURCE_DIR}/third_party/go-librespot/go-librespot"
    CACHE FILEPATH "go-librespot arm64 binary to bundle in the Debian package")
set(ZEROSPOT_REQUIRE_ENGINE OFF CACHE BOOL "Fail packaging when the engine binary is missing")

set(APP_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated/package")
configure_file(
    "${CMAKE_CURRENT_LIST_DIR}/templates/app.desktop.in"
    "${APP_GENERATED_DIR}/${PROJECT_NAME}.desktop"
    @ONLY
)

install(TARGETS ${PROJECT_NAME}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/config/zerospot.conf"
    DESTINATION "/etc/zerospot"
)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/packaging/engine.yml"
    DESTINATION "/etc/zerospot"
)

# The helper programs. ZeroSpot starts them as its own children, as the
# user, only while the app is open: no systemd units, no system accounts,
# nothing that runs as root or at boot.
#   zerospot-engine-launch   go-librespot: sign-in, library, search
#   zerospot-soloist-launch  Spotify Soloist (downloaded per device by zerospot-soloist-fetch)
#   zerospot-queue           Up Next
#   zerospot-setup           the phone page for the Soloist API key (only while its screen is open)
foreach(helper_script IN ITEMS zerospot-engine-launch zerospot-soloist-launch zerospot-soloist-fetch)
    install(PROGRAMS "${CMAKE_CURRENT_SOURCE_DIR}/packaging/${helper_script}.sh"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/${PROJECT_NAME}"
        RENAME "${helper_script}"
    )
endforeach()
if(EXISTS "${ZEROSPOT_ENGINE_BINARY}")
    message(STATUS "Bundling go-librespot engine: ${ZEROSPOT_ENGINE_BINARY}")
    install(PROGRAMS "${ZEROSPOT_ENGINE_BINARY}"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/${PROJECT_NAME}"
        RENAME "go-librespot"
    )
    get_filename_component(ZEROSPOT_ENGINE_DIR "${ZEROSPOT_ENGINE_BINARY}" DIRECTORY)
    foreach(engine_note IN ITEMS LICENSE VERSION DEPENDS)
        if(EXISTS "${ZEROSPOT_ENGINE_DIR}/${engine_note}")
            install(FILES "${ZEROSPOT_ENGINE_DIR}/${engine_note}"
                DESTINATION "${CMAKE_INSTALL_DOCDIR}"
                RENAME "go-librespot-${engine_note}"
            )
        endif()
    endforeach()
elseif(ZEROSPOT_REQUIRE_ENGINE)
    message(FATAL_ERROR "go-librespot engine not found at ${ZEROSPOT_ENGINE_BINARY}. Run tools/build-engine.sh first.")
elseif(NOT USE_DESKTOP)
    message(WARNING "go-librespot engine not found at ${ZEROSPOT_ENGINE_BINARY}: the package will not "
                    "play music until go-librespot is installed (tools/build-engine.sh).")
endif()
install(TARGETS zerospot-setup zerospot-queue zerospot-hide-key
    RUNTIME DESTINATION "${CMAKE_INSTALL_LIBDIR}/${PROJECT_NAME}"
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}/${PROJECT_NAME}"
)
# Release signing key (tools/make-signing-key.sh): tools/install.sh installs
# only packages signed with it.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/packaging/zerospot-release.pub")
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/packaging/zerospot-release.pub"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/zerospot"
    )
endif()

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
    PATTERN "zerospot*.png"
)

install(FILES "${APP_GENERATED_DIR}/${PROJECT_NAME}.desktop"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/APPLaunch/applications"
)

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
set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
# Renamed from ZeroTune: installing ZeroSpot removes the old package; the
# postinst moves its state over.
set(CPACK_DEBIAN_PACKAGE_CONFLICTS "zerotune")
set(CPACK_DEBIAN_PACKAGE_REPLACES "zerotune")
# libpulse0: Soloist plays through the sound server (PipeWire or PulseAudio).
# curl: the Soloist download, album covers, lyrics. fonts-noto-cjk: the UI
# font (also Japanese, Chinese and Korean titles). fonts-dejavu-core: the
# symbols Noto CJK lacks (IPA letters, dice, ◊). libsecret-tools: keeps
# the Soloist API key in the keyring where one runs (Gh0st OS).
# pulseaudio-utils: pactl, for Settings > Output (lists outputs, moves
# ZeroSpot's own stream). A client tool only; no sound server.
set(APP_DEBIAN_DEPENDS "libc6, libstdc++6, libgcc-s1, libfreetype6, libpng16-16, libjpeg62-turbo, zlib1g, libpulse0, curl, fonts-noto-cjk, fonts-dejavu-core, libsecret-tools, pulseaudio-utils")
if(FMT_INCLUDE_DIR AND FMT_LIBRARY)
    string(APPEND APP_DEBIAN_DEPENDS ", libfmt10")
endif()
# Shared libraries of the bundled engine (ALSA, FLAC, mpg123, Ogg/Vorbis), as detected
# by tools/build-engine.sh inside Debian trixie.
if(ZEROSPOT_ENGINE_DIR AND EXISTS "${ZEROSPOT_ENGINE_DIR}/DEPENDS")
    file(READ "${ZEROSPOT_ENGINE_DIR}/DEPENDS" ZEROSPOT_ENGINE_DEPENDS)
    string(STRIP "${ZEROSPOT_ENGINE_DEPENDS}" ZEROSPOT_ENGINE_DEPENDS)
    if(ZEROSPOT_ENGINE_DEPENDS)
        string(APPEND APP_DEBIAN_DEPENDS ", ${ZEROSPOT_ENGINE_DEPENDS}")
        message(STATUS "Engine runtime packages: ${ZEROSPOT_ENGINE_DEPENDS}")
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
foreach(maintainer_script IN ITEMS postinst postrm)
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
    "${APP_GENERATED_DIR}/postrm"
)

include(CPack)
