cmake_minimum_required(VERSION 3.16)
project(linux-capture-audio-obs VERSION 0.1.0 LANGUAGES C)

set(CPACK_PACKAGE_NAME "linux-capture-audio-obs")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "OBS Studio application audio capture source for Linux")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

include(GNUInstallDirs)
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

# ---------------------------------------------------------------------------
# Dependencies
# ---------------------------------------------------------------------------
# libobs: prefer the official config package (libobs-dev ships
# libobsConfig.cmake on Ubuntu/Debian), fall back to the Find module
# for other distros. The Find module must NOT shadow the config package.
find_package(libobs CONFIG QUIET)
if(NOT libobs_FOUND)
	find_package(libobs MODULE REQUIRED)
endif()
# libpipewire-0.3 + spa headers (find via pkg-config)
find_package(PipeWire REQUIRED)

# ---------------------------------------------------------------------------
# Target
# ---------------------------------------------------------------------------
add_library(linux-capture-audio-obs MODULE
    src/plugin-main.c
    src/pipewire-common.c
    src/app-enum.c
    src/app-capture.c
)

target_include_directories(linux-capture-audio-obs PRIVATE
    ${PIPEWIRE_INCLUDE_DIRS}
    ${SPA_INCLUDE_DIR}
)

target_link_libraries(linux-capture-audio-obs PRIVATE
    OBS::libobs
    ${PIPEWIRE_LIBRARIES}
)

target_compile_options(linux-capture-audio-obs PRIVATE -Wall -Wextra)

# Do not prefix the library with "lib"
set_target_properties(linux-capture-audio-obs PROPERTIES PREFIX "")

# ---------------------------------------------------------------------------
# Installation
# ---------------------------------------------------------------------------
install(TARGETS linux-capture-audio-obs
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}/obs-plugins
)

install(DIRECTORY data/locale
    DESTINATION ${CMAKE_INSTALL_DATADIR}/obs/obs-plugins/linux-capture-audio-obs
)

# Build source and binary packages with `cpack` after configuring.
include(CPack)
