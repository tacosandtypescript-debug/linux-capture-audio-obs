# FindPipeWire.cmake
#
# Locates libpipewire-0.3 via pkg-config and the SPA headers that ship
# alongside it (usually under /usr/include/spa-0.2).
#
# Output variables:
#   PIPEWIRE_FOUND        - true if libpipewire was found
#   PIPEWIRE_LIBRARIES    - libraries to link (libpipewire-0.3)
#   PIPEWIRE_INCLUDE_DIRS - include dirs for pipewire-0.3
#   SPA_INCLUDE_DIR       - include dir for the spa-0.2 headers

find_package(PkgConfig REQUIRED)

pkg_check_modules(PIPEWIRE REQUIRED IMPORTED_TARGET libpipewire-0.3)

if(NOT PIPEWIRE_FOUND)
    message(FATAL_ERROR "libpipewire-0.3 was not found. Install libpipewire-0.3-dev (Ubuntu/Debian) or pipewire-devel (Fedora/Arch).")
endif()

# SPA headers are header-only and do not ship their own pkg-config file.
find_path(SPA_INCLUDE_DIR spa/param/audio/format-utils.h
    PATHS
        /usr/include
        /usr/local/include
        ${CMAKE_INSTALL_PREFIX}/include
    PATH_SUFFIXES spa-0.2
)

if(NOT SPA_INCLUDE_DIR)
    message(FATAL_ERROR "SPA headers (spa-0.2) were not found. Install libspa-0.2-dev (Ubuntu/Debian) or pipewire-devel (Fedora/Arch).")
endif()

mark_as_advanced(SPA_INCLUDE_DIR)
