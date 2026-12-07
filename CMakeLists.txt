cmake_minimum_required(VERSION 3.20)
project(AnimaniRecomp VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(WIN32)
    add_compile_definitions(
        WIN32_LEAN_AND_MEAN
        NOMINMAX
    )
elseif(UNIX)
    add_compile_definitions(_POSIX_C_SOURCE=200809L)
endif()

# ── Generated Recompiled Sources ─────────────────────────────────────────
set(ANIMANI_GEN_DIR "${CMAKE_CURRENT_SOURCE_DIR}/build/gen" CACHE PATH
    "Directory containing locally generated recompilation C/H files")

file(GLOB RECOMP_GEN_SOURCES CONFIGURE_DEPENDS "${ANIMANI_GEN_DIR}/*.c")
if(NOT RECOMP_GEN_SOURCES)
    message(FATAL_ERROR
        "No generated sources found in '${ANIMANI_GEN_DIR}'.\n"
        "Run 'python scripts/prepare_game.py' first to generate build/gen/.")
endif()

# ── xboxrecomp Runtime Submodule ─────────────────────────────────────────
set(XBOXRECOMP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/xboxrecomp)

# ── Clean-Room Game Executable ───────────────────────────────────────────
set(GAME_SOURCES
    src/main.c
    src/config.c
    src/paths.c
    src/manual_overrides.c
    src/nv2a_d3d11_backend.c
)

add_executable(AnimaniRecomp
    ${GAME_SOURCES}
    ${RECOMP_GEN_SOURCES}
)

target_include_directories(AnimaniRecomp PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${ANIMANI_GEN_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/xboxrecomp/include
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/xboxrecomp/src/kernel
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/xboxrecomp/src/input
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/xboxrecomp/src/platform
)

# Strict warnings ONLY on clean-room sources under src/
if(MSVC)
    set_source_files_properties(${GAME_SOURCES} PROPERTIES
        COMPILE_OPTIONS "/W4"
        COMPILE_DEFINITIONS "_CRT_SECURE_NO_WARNINGS"
    )
    # Suppress warnings ONLY on generated files and raise section limit
    set_source_files_properties(${RECOMP_GEN_SOURCES} PROPERTIES
        COMPILE_OPTIONS "/w;/bigobj"
        COMPILE_DEFINITIONS "_CRT_SECURE_NO_WARNINGS"
    )
else()
    set_source_files_properties(${GAME_SOURCES} PROPERTIES
        COMPILE_OPTIONS "-Wall;-Wextra;-Wpedantic"
    )
    set_source_files_properties(${RECOMP_GEN_SOURCES} PROPERTIES
        COMPILE_OPTIONS "-w"
    )
endif()

target_link_libraries(AnimaniRecomp PRIVATE xboxrecomp)

if(WIN32)
    target_link_libraries(AnimaniRecomp PRIVATE
        d3d11
        d3dcompiler
        dxgi
        dxguid
        $<IF:$<BOOL:${MINGW}>,xinput1_4,xinput>
        winmm
        dbghelp
    )
    if(MSVC)
        target_link_options(AnimaniRecomp PRIVATE /LARGEADDRESSAWARE)
    endif()
elseif(UNIX AND NOT APPLE)
    set_target_properties(AnimaniRecomp PROPERTIES
        BUILD_RPATH "$ORIGIN/lib"
        INSTALL_RPATH "$ORIGIN/lib"
    )
    target_link_options(AnimaniRecomp PRIVATE "-Wl,-rpath,$ORIGIN/lib")
endif()
