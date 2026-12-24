# StampBuildInfo.cmake: writes BuildInfo.h, the build label in the options dialog,
# from the commit being built.
#
# Run on every build by the FlurryBuildInfo target in CMakeLists.txt, and not only
# when CMake configures. Until 2026-12-15 the label was set at configure time alone,
# so a build directory went on showing whichever commit it was last configured at:
# the Mac's said cb67093 for builds made from later commits.
#
# "+dirty" is added when tracked files have uncommitted changes, so a build of work
# in progress says so rather than passing for the last commit. The header is replaced
# only when its text changes, so an unchanged label recompiles nothing.
#
# Inputs: -DSRC=<source dir>  -DOUT=<BuildInfo.h path>  -DMAJOR=<n>  -DMINOR=<n>

execute_process(
    COMMAND git rev-list --count HEAD
    WORKING_DIRECTORY "${SRC}"
    OUTPUT_VARIABLE FLURRY_BUILD_NUMBER
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
)
if(NOT FLURRY_BUILD_NUMBER MATCHES "^[0-9]+$")
    set(FLURRY_BUILD_NUMBER 0)
endif()

execute_process(
    COMMAND git rev-parse --short HEAD
    WORKING_DIRECTORY "${SRC}"
    OUTPUT_VARIABLE FLURRY_GIT_HASH
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
)
if(NOT FLURRY_GIT_HASH)
    set(FLURRY_GIT_HASH "local")
else()
    execute_process(
        COMMAND git status --porcelain --untracked-files=no
        WORKING_DIRECTORY "${SRC}"
        OUTPUT_VARIABLE FLURRY_GIT_CHANGES
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(NOT "${FLURRY_GIT_CHANGES}" STREQUAL "")
        string(APPEND FLURRY_GIT_HASH "+dirty")
    endif()
endif()

set(FLURRY_VERSION_MAJOR "${MAJOR}")
set(FLURRY_VERSION_MINOR "${MINOR}")

configure_file("${SRC}/cmake/BuildInfo.h.in" "${OUT}.new" @ONLY)
execute_process(COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${OUT}.new" "${OUT}")
file(REMOVE "${OUT}.new")
message(STATUS "Build label: v${MAJOR}.${MINOR}.${FLURRY_BUILD_NUMBER} (${FLURRY_GIT_HASH})")
