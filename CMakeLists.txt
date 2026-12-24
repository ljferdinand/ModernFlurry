cmake_minimum_required(VERSION 3.20)

if(APPLE)
    # Enforce Apple Silicon (arm64) and macOS 15.0+ before project() initializes compilers
    if(DEFINED CMAKE_OSX_ARCHITECTURES AND NOT CMAKE_OSX_ARCHITECTURES STREQUAL "" AND NOT CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
        message(FATAL_ERROR "macOS builds support Apple Silicon (arm64) only. Intel (x86_64) is not supported.")
    endif()
    set(CMAKE_OSX_ARCHITECTURES "arm64" CACHE STRING "Build architectures for macOS" FORCE)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "15.0" CACHE STRING "Minimum macOS deployment version" FORCE)
endif()

project(ModernFlurry
    VERSION 1.1.0
    LANGUAGES CXX C
    DESCRIPTION "ModernFlurry screensaver for Windows 10/11 and macOS 15+ (Apple Silicon)"
)

# ── Build Number & Git Metadata ──────────────────────────────────────────────
# 1.1 from the public release on (Luke, 2026-12-20). The public repository starts with
# fresh history, so its count of commits starts again at 1; as 1.1 its labels (v1.1.N)
# never read like the private builds' older v1.0.N. The project version above matches.
set(FLURRY_VERSION_MAJOR 1)
set(FLURRY_VERSION_MINOR 1)

execute_process(
    COMMAND git rev-list --count HEAD
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    OUTPUT_VARIABLE FLURRY_BUILD_NUMBER
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
)
if(NOT FLURRY_BUILD_NUMBER MATCHES "^[0-9]+$")
    set(FLURRY_BUILD_NUMBER 0)
endif()

execute_process(
    COMMAND git rev-parse --short HEAD
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    OUTPUT_VARIABLE FLURRY_GIT_HASH
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
)
if(NOT FLURRY_GIT_HASH)
    set(FLURRY_GIT_HASH "local")
endif()

set(FLURRY_BUNDLE_VERSION "${FLURRY_VERSION_MAJOR}.${FLURRY_VERSION_MINOR}.${FLURRY_BUILD_NUMBER}")

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/BuildInfo.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/BuildInfo.h"
    @ONLY
)
include_directories("${CMAKE_CURRENT_BINARY_DIR}/generated")

# ── Holiday preset: test builds only ─────────────────────────────────────────
# -DFLURRY_HOLIDAY_DATE=MMDD runs the Holiday preset as if the local date were that day,
# to try its phases out of season (src/FlurryHoliday.h): 1201 the season look, 1231 the
# fireworks, 1130 out of season. Jan 1 is 101, not 0101. Use a build directory of its
# own: the value stays in that directory's cache, and everything built there shows that
# day's phase on every day. -DFLURRY_HOLIDAY_DATE= clears it. Shipping builds leave it
# empty.
set(FLURRY_HOLIDAY_DATE "" CACHE STRING "Test builds only: run the Holiday preset as if the date were MMDD (Jan 1 is 101)")
if(NOT FLURRY_HOLIDAY_DATE STREQUAL "")
    if(NOT FLURRY_HOLIDAY_DATE MATCHES "^[1-9][0-9]?[0-3][0-9]$")
        message(FATAL_ERROR "FLURRY_HOLIDAY_DATE must be MMDD with no leading zero (1231, or 101 for Jan 1), not '${FLURRY_HOLIDAY_DATE}'")
    endif()
    message(WARNING "FLURRY_HOLIDAY_DATE=${FLURRY_HOLIDAY_DATE}: this build runs the Holiday preset as if it were that date, every day. Do not ship it.")
    add_compile_definitions(FLURRY_HOLIDAY_DATE=${FLURRY_HOLIDAY_DATE})
endif()

# The configure-time BuildInfo.h above is the first build's. This target restamps it
# on every build, so the options dialog's label always names the commit compiled,
# with "+dirty" for uncommitted changes (cmake/StampBuildInfo.cmake). The bundle
# versions in Info.plist still come from configure time.
add_custom_target(FlurryBuildInfo ALL
    COMMAND "${CMAKE_COMMAND}"
        "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUT=${CMAKE_CURRENT_BINARY_DIR}/generated/BuildInfo.h"
        "-DMAJOR=${FLURRY_VERSION_MAJOR}"
        "-DMINOR=${FLURRY_VERSION_MINOR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/StampBuildInfo.cmake"
    BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/generated/BuildInfo.h"
    COMMENT "Stamping the build label"
    VERBATIM
)

# ── Shared cross-platform simulation core ──────────────────────────────────────
set(FLURRY_COMMON_SOURCES
    src/Smoke.cpp
    src/Spark.cpp
    src/Star.cpp
    src/Texture.cpp
    src/PresetIO.cpp
    src/AudioAnalyzer.cpp
    src/FlurryClassicPresets.cpp
)

set(FLURRY_COMMON_HEADERS
    src/Flurry.h
    src/stdafx.h
    src/PresetIO.h
    src/AudioAnalyzer.h
    src/FlurryClassicPresets.h
    src/FlurryPresetConfig.h
    src/FlurryModernMath.h
    src/FlurryModernIntegration.h
    src/FlurryModernShaderSource.h
    src/FlurryModernPresets.h
    src/FlurryModernEmitters.h
    src/FlurryModernSimulation.h
    src/FlurryModernTuning.h
    src/FlurryPresetRegistry.h
)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ── Windows x64 Target (.scr) ──────────────────────────────────────────────────
if(WIN32)
    if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
        message(FATAL_ERROR "Only 64-bit (x64) Windows builds are supported. Configure with: cmake -A x64")
    endif()

    add_executable(Flurry WIN32
        ${FLURRY_COMMON_SOURCES}
        ${FLURRY_COMMON_HEADERS}
        src/Flurry.cpp
        src/D3D11Renderer.cpp
        src/D3D11Renderer.h
        src/FlurryModernD3D11Pass.h
        src/AudioReactiveWin.cpp
        src/AudioReactiveWin.h
        resources/Resource.h
        resources/Flurry.rc
    )

    set_target_properties(Flurry PROPERTIES
        SUFFIX ".scr"
        OUTPUT_NAME "ModernFlurry"
    )
    add_dependencies(Flurry FlurryBuildInfo)   # the label is stamped before Flurry.cpp compiles

    target_include_directories(Flurry PRIVATE src/ resources/)

    target_compile_definitions(Flurry PRIVATE
        WIN32
        _WINDOWS
        _WIN32_WINNT=0x0A00
        WINVER=0x0A00
        _USE_MATH_DEFINES
        NOMINMAX
    )

    if(MSVC)
        target_compile_options(Flurry PRIVATE /W3 /wd4996 /wd4244 /wd4305)
        target_link_options(Flurry PRIVATE /MANIFEST:NO)
    endif()

    target_link_libraries(Flurry PRIVATE
        scrnsave.lib
        comctl32.lib
        d3d11.lib
        dxgi.lib
        d3dcompiler.lib
        ole32.lib
        comdlg32.lib
        shell32.lib
        ws2_32.lib
    )

    # Debug symbols for release builds (C12.18.2026a, 2026-12-18): a PDB beside the .scr,
    # so a crash dump from someone's machine can be read. /Zi only adds debug information.
    # /DEBUG would otherwise turn off /OPT:REF and /OPT:ICF, so both are named to keep the
    # binary as it was, and /PDBALTPATH:%_PDB% records only the PDB's file name in the
    # .scr, not the folder it was built in. CI keeps the PDB with each release
    # (.github/workflows/release.yml).
    target_compile_options(Flurry PRIVATE $<$<CONFIG:Release>:/Zi>)
    target_link_options(Flurry PRIVATE
        $<$<CONFIG:Release>:/DEBUG> $<$<CONFIG:Release>:/OPT:REF> $<$<CONFIG:Release>:/OPT:ICF>
        $<$<CONFIG:Release>:/PDBALTPATH:%_PDB%>)
    set_target_properties(Flurry PROPERTIES PDB_NAME "ModernFlurry")

# ── macOS 15+ ARM64 Targets (screen saver extension + host app) ───────────────
elseif(APPLE)
    enable_language(OBJCXX)

    # ModernFlurry ships on macOS only as ModernFlurry.app with the screen saver
    # embedded as ModernFlurryExtension.appex. The legacy standalone .saver target
    # (loaded by legacyScreenSaver.appex) was removed deliberately; do not re-add it.

    # ── macOS 15+ App Extension Target (ModernFlurryExtension.appex) ───────────
    add_executable(ModernFlurryExtension MACOSX_BUNDLE
        ${FLURRY_COMMON_SOURCES}
        ${FLURRY_COMMON_HEADERS}
        macos/FlurryMac.mm
        macos/MetalRenderer.mm
        macos/MetalRenderer.h
        macos/FlurryModernMetalPass.h
        macos/AudioReactiveMac.mm
        macos/AudioReactiveMac.h
        macos/appex/ModernFlurryExtension.mm
        macos/appex/ScreenSaverPrivate.h
    )

    set_target_properties(ModernFlurryExtension PROPERTIES
        BUNDLE_EXTENSION "appex"
        OUTPUT_NAME "ModernFlurryExtension"
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/macos/appex/ExtensionInfo.plist.in"
    )
    add_dependencies(ModernFlurryExtension FlurryBuildInfo)   # the label is stamped before FlurryMac.mm compiles

    target_include_directories(ModernFlurryExtension PRIVATE src/ macos/ macos/appex/)
    target_compile_definitions(ModernFlurryExtension PRIVATE _USE_MATH_DEFINES)
    target_compile_options(ModernFlurryExtension PRIVATE
        -Wall
        -Wno-deprecated-declarations
        -fapplication-extension
        $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>
    )
    target_link_options(ModernFlurryExtension PRIVATE
        -fapplication-extension
        -Wl,-e,_NSExtensionMain
    )
    target_link_libraries(ModernFlurryExtension PRIVATE
        "-framework ScreenSaver"
        "-framework Cocoa"
        "-framework Metal"
        "-framework QuartzCore"
        "-framework CoreGraphics"
        "-framework UniformTypeIdentifiers"
        "-framework AVFoundation"
        "-framework CoreAudio"
        "-framework AudioToolbox"
    )

    add_custom_command(TARGET ModernFlurryExtension POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_BUNDLE_CONTENT_DIR:ModernFlurryExtension>/Resources"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/resources/macos/thumbnail.png"
            "${CMAKE_CURRENT_SOURCE_DIR}/resources/macos/thumbnail@2x.png"
            "$<TARGET_BUNDLE_CONTENT_DIR:ModernFlurryExtension>/Resources/"
        COMMENT "Bundling thumbnails into ModernFlurryExtension.appex"
    )

    # ── macOS 15+ Host App Target (ModernFlurry.app) ───────────────────────────
    add_executable(ModernFlurryApp MACOSX_BUNDLE
        macos/appex/ModernFlurryHostMain.mm
        resources/macos/AppIcon.icns
        LICENSE
    )
    # The app's icon, from an Event Horizon render (modernflurry-render); named by
    # CFBundleIconFile in HostInfo.plist.in.
    set_source_files_properties(resources/macos/AppIcon.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    # The license, in the app's Resources (C12.19.2026b, 2026-12-19): the BSD license that Flurry
    # and its Windows port came under asks a binary distribution to carry its notice, and the
    # app is what ships. Windows shows it in the About box (kLicenseText, src/Flurry.cpp).
    set_source_files_properties(LICENSE PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    add_dependencies(ModernFlurryApp ModernFlurryExtension)
    add_dependencies(ModernFlurryApp FlurryBuildInfo)   # its window shows the build label

    set_target_properties(ModernFlurryApp PROPERTIES
        OUTPUT_NAME "ModernFlurry"
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/macos/appex/HostInfo.plist.in"
    )

    target_compile_options(ModernFlurryApp PRIVATE
        -Wall
        $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>
    )
    target_link_libraries(ModernFlurryApp PRIVATE
        "-framework Cocoa"
        "-framework CoreAudio"
    )

    # Debug information in release builds, for the dSYMs CI keeps with each release
    # (C12.18.2026a, 2026-12-18). -g adds information beside the code and changes none of
    # it, so renders and the simulation stay byte for byte as they were.
    foreach(_flurry_target ModernFlurryExtension ModernFlurryApp)
        target_compile_options(${_flurry_target} PRIVATE $<$<CONFIG:Release>:-g>)
    endforeach()

    set(FLURRY_CODESIGN_IDENTITY "" CACHE STRING "macOS code signing identity (empty = auto-detect Developer ID, fallback to ad-hoc -)")
    if(FLURRY_CODESIGN_IDENTITY STREQUAL "")
        set(_flurry_preferred_id "Developer ID Application: Luke Ferdinand (J56P5CG5JR)")
        execute_process(
            COMMAND security find-identity -v -p codesigning
            OUTPUT_VARIABLE _flurry_identities
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET
        )
        string(FIND "${_flurry_identities}" "\"${_flurry_preferred_id}\"" _flurry_pref_idx)
        if(NOT _flurry_pref_idx EQUAL -1)
            set(_flurry_effective_codesign_id "${_flurry_preferred_id}")
        elseif(_flurry_identities MATCHES "\"(Developer ID Application: [^\"]+)\"")
            set(_flurry_effective_codesign_id "${CMAKE_MATCH_1}")
        else()
            set(_flurry_effective_codesign_id "-")
            message(WARNING "No Developer ID Application signing identity found in keychain; falling back to ad-hoc signing (-). macOS TCC grants (System Audio Recording, Microphone) will not persist across rebuilds. Pass -DFLURRY_CODESIGN_IDENTITY=... to override.")
        endif()
    else()
        set(_flurry_effective_codesign_id "${FLURRY_CODESIGN_IDENTITY}")
    endif()
    message(STATUS "macOS code signing identity: ${_flurry_effective_codesign_id}")

    # Signs locally with the Developer ID but without --timestamp, which would need
    # network access to Apple's timestamp service. CI re-signs with --timestamp for
    # notarization and must pass these same --entitlements files, or the extension
    # loses its sandbox entitlement and will not load (.github/workflows/release.yml).
    add_custom_target(ModernFlurryBundle ALL
        DEPENDS ModernFlurryApp ModernFlurryExtension
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_BUNDLE_CONTENT_DIR:ModernFlurryApp>/PlugIns"
        COMMAND ${CMAKE_COMMAND} -E rm -rf "$<TARGET_BUNDLE_CONTENT_DIR:ModernFlurryApp>/PlugIns/ModernFlurryExtension.appex"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "$<TARGET_BUNDLE_DIR:ModernFlurryExtension>"
            "$<TARGET_BUNDLE_CONTENT_DIR:ModernFlurryApp>/PlugIns/ModernFlurryExtension.appex"
        COMMAND xattr -cr "$<TARGET_BUNDLE_DIR:ModernFlurryApp>"
        COMMAND codesign --force --sign "${_flurry_effective_codesign_id}" --options runtime
            --entitlements "${CMAKE_CURRENT_SOURCE_DIR}/macos/appex/ModernFlurryExtension.entitlements"
            "$<TARGET_BUNDLE_CONTENT_DIR:ModernFlurryApp>/PlugIns/ModernFlurryExtension.appex"
        COMMAND codesign --force --sign "${_flurry_effective_codesign_id}" --options runtime
            --entitlements "${CMAKE_CURRENT_SOURCE_DIR}/macos/appex/ModernFlurryHost.entitlements"
            "$<TARGET_BUNDLE_DIR:ModernFlurryApp>"
        COMMENT "Embedding and signing ModernFlurry.app + ModernFlurryExtension.appex"
        VERBATIM
    )

    # A command-line tool that renders a modern preset into a PNG through the screen
    # saver's own Metal pass, for thumbnails and icon art (macos/tools/ModernFlurryRender.mm).
    # Not part of the app, and not built by default:
    #   cmake --build ~/Builds/ModernFlurry --target modernflurry-render
    add_executable(modernflurry-render EXCLUDE_FROM_ALL macos/tools/ModernFlurryRender.mm)
    target_include_directories(modernflurry-render PRIVATE src/ macos/)
    target_compile_definitions(modernflurry-render PRIVATE _USE_MATH_DEFINES)
    target_compile_options(modernflurry-render PRIVATE -Wall $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
    target_link_libraries(modernflurry-render PRIVATE
        "-framework Foundation"
        "-framework Metal"
        "-framework QuartzCore"
        "-framework CoreGraphics"
        "-framework ImageIO"
    )
else()
    message(FATAL_ERROR "Unsupported platform. Flurry supports Windows x64 and macOS 15+ (arm64).")
endif()

option(FLURRY_BUILD_TESTS "Build simulation regression tests" ON)
if(FLURRY_BUILD_TESTS)
    enable_testing()

    function(flurry_add_test target_name)
        add_executable(${target_name} ${ARGN})
        target_include_directories(${target_name} PRIVATE src/)
        target_compile_definitions(${target_name} PRIVATE
            _USE_MATH_DEFINES
            $<$<BOOL:${WIN32}>:NOMINMAX>
        )
        if(MSVC)
            target_compile_options(${target_name} PRIVATE /W3 /wd4996 /wd4244 /wd4305)
        elseif(NOT target_name STREQUAL "classic_presets_equivalence")
            target_compile_options(${target_name} PRIVATE -Wall -Wextra)
        else()
            target_compile_options(${target_name} PRIVATE -Wall)
        endif()
        add_test(NAME ${target_name} COMMAND ${target_name})
    endfunction()

    flurry_add_test(classic_presets_equivalence
        tests/classic_presets_equivalence.cpp
        src/FlurryClassicPresets.cpp
        src/Smoke.cpp
        src/Spark.cpp
        src/Star.cpp
    )
    target_include_directories(classic_presets_equivalence PRIVATE macos/ resources/)

    flurry_add_test(modern_beat_light_check    tests/modern_beat_light_check.cpp)
    flurry_add_test(holiday_calendar_check     tests/holiday_calendar_check.cpp src/PresetIO.cpp)
    flurry_add_test(modern_clock_check         tests/modern_clock_check.cpp)
    flurry_add_test(modern_stream_colors_check tests/modern_stream_colors_check.cpp)
    flurry_add_test(modern_tuning_check        tests/modern_tuning_check.cpp)
    flurry_add_test(preset_io_check            tests/preset_io_check.cpp src/PresetIO.cpp)
endif()
