# Findlibobs.cmake
#
# Module-mode fallback for find_package(libobs). CMake first tries CONFIG
# mode (libobsConfig.cmake shipped by the libobs-dev package); this module
# is only used when that config file is not available, and falls back to
# locating libobs via find_path/find_library.

find_path(LIBOBS_INCLUDE_DIR obs.h
    PATHS
        /usr/include
        /usr/local/include
        ${CMAKE_INSTALL_PREFIX}/include
    PATH_SUFFIXES obs libobs
)

find_library(LIBOBS_LIBRARY NAMES obs
    PATHS
        /usr/lib
        /usr/local/lib
        ${CMAKE_INSTALL_PREFIX}/lib
)

if(LIBOBS_INCLUDE_DIR AND LIBOBS_LIBRARY AND NOT TARGET OBS::libobs)
    add_library(OBS::libobs SHARED IMPORTED)
    set_target_properties(OBS::libobs PROPERTIES
        IMPORTED_LOCATION "${LIBOBS_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${LIBOBS_INCLUDE_DIR}")
endif()

if(NOT TARGET OBS::libobs)
    set(libobs_FOUND FALSE)
    message(FATAL_ERROR
        "libobs was not found. Install libobs-dev (Ubuntu/Debian) or "
        "build OBS Studio from source and point CMake to it with -DOBS_DIR=...")
endif()

set(libobs_FOUND TRUE)
