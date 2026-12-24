cmake_minimum_required(VERSION 3.12)

#project name
#version: MAJOR.MINOR.PATCH, see RELEASE.md
project(cmusic VERSION 0.5.0)
enable_testing()

set(DAEMON ${PROJECT_NAME}d)

#git commit of the build (updated when cmake runs); "unknown" outside a git checkout
execute_process(COMMAND git describe --always --dirty
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
    OUTPUT_VARIABLE CMUSIC_GIT OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
IF(NOT CMUSIC_GIT)
    set(CMUSIC_GIT "unknown")
ENDIF()
message(STATUS "cmusic ${PROJECT_VERSION} (git ${CMUSIC_GIT})")

#
# C++ 14
#
IF(CMAKE_BUILD_TYPE STREQUAL "Debug")
    message("debug mode")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} ${CMAKE_C_FLAGS_DEBUG} -g -std=c++17 -fexceptions -Wno-psabi -Og")
ELSE(CMAKE_BUILD_TYPE NOT STREQUAL "Debug")
    message("release with debug info mode")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} ${CMAKE_C_FLAGS_RELWITHDEBINFO} -std=c++17 -fexceptions -Wno-psabi")
ENDIF(CMAKE_BUILD_TYPE STREQUAL "Debug")

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

message( STATUS "CMAKE_C_FLAGS_RELWITHDEBINFO is ${CMAKE_C_FLAGS_RELWITHDEBINFO}")
message( STATUS "CMAKE_C_FLAGS_DEBUG is ${CMAKE_C_FLAGS_DEBUG}")

message( STATUS "GCC is ${CMAKE_CXX_COMPILER_VERSION}")
message( STATUS "CMAKE_CXX_FLAGS:  ${CMAKE_CXX_FLAGS}" )

#Pi-Robot folder
set(PI_ROBOT_HOME ${PROJECT_SOURCE_DIR}/../../pi-robot)
set(PI_ROBOT_HOME_BUILD ${PI_ROBOT_HOME}/build)
message(STATUS "PI_ROBOT_HOME:  ${PI_ROBOT_HOME}")

IF(REAL_HARDWARE)
    set(THIRD_PARTY_HOME "${CMAKE_SOURCE_DIR}/../third-party")
ELSE(REAL_HARDWARE)
  IF($ENV{USER} STREQUAL "pi")
    set(REAL_HARDWARE 1)
    set(THIRD_PARTY_HOME "${CMAKE_SOURCE_DIR}/../third-party")
  ELSE($ENV{USER} STREQUAL "pi")
    set(REAL_HARDWARE 0)
    set(THIRD_PARTY_HOME "$ENV{HOME}/third-party")
  ENDIF($ENV{USER} STREQUAL "pi")
ENDIF(REAL_HARDWARE)

message( STATUS "REAL_HARDWARE: ${REAL_HARDWARE}")
#message( STATUS "THIRD_PARTY_HOME: ${THIRD_PARTY_HOME}")

#
# pi-robot libraries: first the pi-robot build folder (a fresh build that may not be
# installed yet, matching the headers from the source tree), then the installed
# libpi-robot package (/usr/lib). Override the folder with -DPI_ROBOT_HOME_BUILD=<path>.
#
set(PI_ROBOT_HOME_BUILD ${PI_ROBOT_HOME_BUILD} CACHE PATH "pi-robot build folder, searched before the installed libraries")
set(PI_LIB_SOURCES "")
foreach(pair "PIUTILS_LIB:pi-utils" "PILIBRARY_LIB:pi-library")
    string(REPLACE ":" ";" pair_list ${pair})
    list(GET pair_list 0 var)
    list(GET pair_list 1 lib)
    #search again on every configure: a new build or install is picked up
    unset(${var} CACHE)
    find_library(${var} NAMES ${lib} PATHS ${PI_ROBOT_HOME_BUILD} NO_DEFAULT_PATH)
    IF(${var})
        list(APPEND PI_LIB_SOURCES "build")
    ELSE()
        find_library(${var} NAMES ${lib})
        IF(NOT ${var})
            message(FATAL_ERROR "${lib} not found: build pi-robot (${PI_ROBOT_HOME_BUILD}) or install the libpi-robot package")
        ENDIF()
        list(APPEND PI_LIB_SOURCES "installed")
    ENDIF()
    message(STATUS "${lib}: ${${var}}")
endforeach()
list(REMOVE_DUPLICATES PI_LIB_SOURCES)
list(LENGTH PI_LIB_SOURCES n_sources)
IF(n_sources GREATER 1)
    message(WARNING "pi-robot libraries come from both ${PI_ROBOT_HOME_BUILD} and the installed package: rebuild pi-robot completely or install it")
ENDIF()

#
# FFTW3 (double precision)
#   1. FFTW_HOME: FFTW source build tree (api/, .libs/) or install prefix (include/, lib/)
#   2. system folders (libfftw3-dev package, /usr/local after "make install")
# A candidate is used only if a test program links against it (rejects e.g. an x86_64
# libfftw3.a copied to the Raspberry Pi).
#
set(FFTW_HOME ${PROJECT_SOURCE_DIR}/fftw-3.3.11 CACHE PATH "FFTW3 source build tree or install prefix")

include(CheckCSourceCompiles)
function(fftw_check_link inc lib result)
    set(CMAKE_REQUIRED_INCLUDES ${inc})
    set(CMAKE_REQUIRED_LIBRARIES ${lib} m)
    set(CMAKE_REQUIRED_QUIET ON)
    unset(_FFTW_LINK_OK CACHE)
    check_c_source_compiles("#include <fftw3.h>
int main(void){ fftw_plan p = fftw_plan_dft_r2c_1d(8, 0, 0, FFTW_ESTIMATE); (void)p; return 0; }" _FFTW_LINK_OK)
    set(${result} ${_FFTW_LINK_OK} PARENT_SCOPE)
    unset(_FFTW_LINK_OK CACHE)
endfunction()

#search again on every configure so a changed FFTW_HOME or a new install is picked up
unset(FFTW3_HOME_INC CACHE)
unset(FFTW3_HOME_LIB CACHE)
unset(FFTW3_SYS_INC CACHE)
unset(FFTW3_SYS_LIB CACHE)
unset(FFTW3_INCLUDE_DIR)
unset(FFTW3_LIB)

find_path(FFTW3_HOME_INC fftw3.h PATHS ${FFTW_HOME}/api ${FFTW_HOME}/include NO_DEFAULT_PATH)
find_library(FFTW3_HOME_LIB NAMES fftw3 PATHS ${FFTW_HOME}/.libs ${FFTW_HOME}/lib NO_DEFAULT_PATH)
IF(FFTW3_HOME_INC AND FFTW3_HOME_LIB)
    fftw_check_link(${FFTW3_HOME_INC} ${FFTW3_HOME_LIB} _fftw_home_ok)
    IF(_fftw_home_ok)
        set(FFTW3_INCLUDE_DIR ${FFTW3_HOME_INC})
        set(FFTW3_LIB ${FFTW3_HOME_LIB})
    ELSE()
        message(WARNING "FFTW3 in ${FFTW_HOME} cannot be linked (built for another architecture?), trying system FFTW3")
    ENDIF()
ENDIF()

IF(NOT FFTW3_LIB)
    find_path(FFTW3_SYS_INC fftw3.h)
    find_library(FFTW3_SYS_LIB NAMES fftw3)
    IF(FFTW3_SYS_INC AND FFTW3_SYS_LIB)
        fftw_check_link(${FFTW3_SYS_INC} ${FFTW3_SYS_LIB} _fftw_sys_ok)
        IF(_fftw_sys_ok)
            set(FFTW3_INCLUDE_DIR ${FFTW3_SYS_INC})
            set(FFTW3_LIB ${FFTW3_SYS_LIB})
        ENDIF()
    ENDIF()
ENDIF()

IF(NOT FFTW3_LIB)
    message(FATAL_ERROR "FFTW3 not found. Install libfftw3-dev, or build FFTW (./configure && make) "
        "and pass its source or install folder with -DFFTW_HOME=<path> (current: ${FFTW_HOME})")
ENDIF()
message(STATUS "FFTW3_INCLUDE_DIR: ${FFTW3_INCLUDE_DIR}")
message(STATUS "FFTW3_LIB: ${FFTW3_LIB}")

#
# SDL2 (optional): screen consumer, --screen
#
find_package(PkgConfig QUIET)
IF(PkgConfig_FOUND)
    pkg_check_modules(SDL2 QUIET sdl2)
ENDIF()
IF(SDL2_FOUND)
    message(STATUS "SDL2 ${SDL2_VERSION}: screen output enabled")
    add_compile_definitions(CMUSIC_SCREEN)
    include_directories(${SDL2_INCLUDE_DIRS})
    set(EXTRA_LIBS ${EXTRA_LIBS} ${SDL2_LIBRARIES})
ELSE()
    message(WARNING "SDL2 not found (install libsdl2-dev): built without screen output")
ENDIF()

set(EXTRA_LIBS ${EXTRA_LIBS} ${PIUTILS_LIB} ${PILIBRARY_LIB} ${FFTW3_LIB} asound pthread dl curl crypt)

message( STATUS "CMAKE_SYSTEM_PROCESSOR: ${CMAKE_SYSTEM_PROCESSOR}")
#pi-utils uses fmt (x86_64 and ARM builds of pi-robot)
find_library(FMT_LIB fmt)
IF(FMT_LIB)
    set(EXTRA_LIBS ${EXTRA_LIBS} ${FMT_LIB})
ELSE()
    message(WARNING "fmt not found (install libfmt-dev): pi-utils may not link")
ENDIF()

#64-bit std::atomic on 32-bit ARM (armv7l) needs libatomic
IF(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    find_library(ATOMIC_LIB NAMES atomic libatomic.so.1)
    IF(ATOMIC_LIB)
        set(EXTRA_LIBS ${EXTRA_LIBS} ${ATOMIC_LIB})
    ELSE()
        set(EXTRA_LIBS ${EXTRA_LIBS} atomic)   #gcc finds it in its own library folder
    ENDIF()
ENDIF()

#IF($ENV{USER} STREQUAL "pi")
#    find_library(BCM_HOST_LIB bcm_host PATH "/opt/vc/lib")
#    set(EXTRA_LIBS ${EXTRA_LIBS} ${BCM_HOST_LIB})
#ENDIF($ENV{USER} STREQUAL "pi")

message(STATUS "EXTRA_LIBS (proj):  ${EXTRA_LIBS}")

configure_file(version.h.in ${PROJECT_SOURCE_DIR}/version.h)

include_directories(BEFORE
    ${PI_ROBOT_HOME}
    ${PI_ROBOT_HOME}/pi-utils
    ${PI_ROBOT_HOME}/pi-library
    ${FFTW3_INCLUDE_DIR}
)

aux_source_directory(${PROJECT_SOURCE_DIR} CMUSIC_SOURCES)

add_executable(${DAEMON} ${CMUSIC_SOURCES})
target_link_libraries(${DAEMON} ${EXTRA_LIBS})

add_subdirectory(${PROJECT_SOURCE_DIR}/tests)

