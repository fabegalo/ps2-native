# PS2Recomp is the execution layer, consumed with locked patches at the commit pinned in
# deps.lock.json (as x360-native consumes ReXGlue):
#   ps2xRecomp/ps2xAnalyzer  built as their own top-level project (README flow)
#   ps2xRuntime/ps2xIOP      added here; each prepared game links ps2_runtime
include(ExternalProject)
include(FetchContent)

set(PS2N_LOCK_FILE "${CMAKE_CURRENT_LIST_DIR}/../deps.lock.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PS2N_LOCK_FILE}")
file(READ "${PS2N_LOCK_FILE}" _ps2n_lock)
string(JSON PS2N_PS2RECOMP_URL GET "${_ps2n_lock}" ps2recomp url)
string(JSON PS2N_PS2RECOMP_COMMIT GET "${_ps2n_lock}" ps2recomp commit)

set(_ps2n_submodule "${CMAKE_CURRENT_LIST_DIR}/../external/ps2recomp")
if(EXISTS "${_ps2n_submodule}/ps2xRuntime/CMakeLists.txt")
    set(_ps2n_default_source "${_ps2n_submodule}")
else()
    set(_ps2n_default_source "")
endif()
set(PS2N_PS2RECOMP_SOURCE_DIR "${_ps2n_default_source}" CACHE PATH
    "PS2Recomp checkout at the pinned commit (default: the external/ps2recomp submodule; empty: fetch it)")
if(PS2N_PS2RECOMP_SOURCE_DIR)
    set(_ps2recomp "${PS2N_PS2RECOMP_SOURCE_DIR}")
else()
    FetchContent_Declare(ps2recomp GIT_REPOSITORY "${PS2N_PS2RECOMP_URL}" GIT_TAG "${PS2N_PS2RECOMP_COMMIT}"
        GIT_PROGRESS FALSE SOURCE_SUBDIR ps2n-no-configure)
    FetchContent_MakeAvailable(ps2recomp)
    set(_ps2recomp "${ps2recomp_SOURCE_DIR}")
endif()

find_package(Git REQUIRED)
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${_ps2recomp}" rev-parse HEAD
    OUTPUT_VARIABLE _actual OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE _result)
if(NOT _result EQUAL 0 OR NOT _actual STREQUAL PS2N_PS2RECOMP_COMMIT)
    message(FATAL_ERROR "PS2Recomp at ${_ps2recomp} is ${_actual}; deps.lock.json pins ${PS2N_PS2RECOMP_COMMIT}")
endif()
# As with ReXGlue, accept only the patched files and exact bytes in the lock.
set(_patched_files "")
string(JSON _patch_count LENGTH "${_ps2n_lock}" ps2recomp patches)
if(_patch_count GREATER 0)
    math(EXPR _last_patch "${_patch_count} - 1")
    foreach(_i RANGE ${_last_patch})
        string(JSON _patch GET "${_ps2n_lock}" ps2recomp patches ${_i})
        string(JSON _file GET "${_patch}" file)
        string(JSON _want GET "${_patch}" sha256)
        file(READ "${PROJECT_SOURCE_DIR}/${_file}" _text)
        string(REPLACE "\r\n" "\n" _text "${_text}")
        string(SHA256 _have "${_text}")
        if(NOT _have STREQUAL _want)
            message(FATAL_ERROR "PS2Recomp patch hash mismatch: ${_file}")
        endif()
        string(JSON _files GET "${_patch}" files)
        string(JSON _file_count LENGTH "${_files}")
        math(EXPR _last_file "${_file_count} - 1")
        foreach(_j RANGE ${_last_file})
            string(JSON _path MEMBER "${_files}" ${_j})
            # Patches apply in order; a file touched by several must match the last result.
            string(JSON "_want_${_path}" GET "${_files}" "${_path}")
            list(APPEND _patched_files "${_path}")
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/${_file}")
            # CMake already tracks the SDK's own scripts; listing them again duplicates a Ninja output.
            if(NOT _path MATCHES "(CMakeLists\\.txt|\\.cmake)$" AND EXISTS "${_ps2recomp}/${_path}")
                set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_ps2recomp}/${_path}")
            endif()
        endforeach()
    endforeach()
    list(REMOVE_DUPLICATES _patched_files)
    foreach(_path IN LISTS _patched_files)
        # An empty hash is a file the patches delete.
        if(NOT EXISTS "${_ps2recomp}/${_path}")
            set(_have "")
        else()
            file(READ "${_ps2recomp}/${_path}" _text)
            string(REPLACE "\r\n" "\n" _text "${_text}")
            string(SHA256 _have "${_text}")
        endif()
        if(NOT _have STREQUAL "${_want_${_path}}")
            message(FATAL_ERROR "PS2Recomp patch missing/modified: ${_path}. Run scripts/apply-sdk-patches.ps1")
        endif()
    endforeach()
endif()
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${_ps2recomp}" diff HEAD --name-only
    OUTPUT_VARIABLE _changes OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE _result)
if(NOT _result EQUAL 0)
    message(FATAL_ERROR "Cannot inspect PS2Recomp working tree")
endif()
string(REPLACE "\n" ";" _changes "${_changes}")
foreach(_path IN LISTS _changes)
    if(NOT _path IN_LIST _patched_files)
        message(FATAL_ERROR "Unrecorded PS2Recomp change: ${_path}")
    endif()
endforeach()
set(PS2N_PS2RECOMP_DIR "${_ps2recomp}")

# ARM64 hosts: PS2Recomp's SSE code goes through sse2neon, pinned in deps.lock.json host_libraries.
set(_ps2n_sse2neon "${PROJECT_SOURCE_DIR}/external/sse2neon")
set(_ps2n_cpu "${CMAKE_SYSTEM_PROCESSOR}")
if(MSVC)
    set(_ps2n_cpu "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}")
endif()
if(_ps2n_cpu MATCHES "^(aarch64|arm64|ARM64)$")
    if(NOT EXISTS "${_ps2n_sse2neon}/sse2neon.h")
        message(FATAL_ERROR "sse2neon missing; run scripts/fetch-pcsx2-components.py --group host_libraries")
    endif()
    include_directories(SYSTEM "${_ps2n_sse2neon}")
    add_compile_definitions(USE_SSE2NEON)
    if(MSVC)
        add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/Zc:preprocessor>)  # sse2neon rejects the traditional preprocessor
    endif()
elseif(NOT MSVC OR CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    # PS2Recomp's 128-bit code uses SSE4.1 intrinsics; MSVC x64 accepts them without a flag, Clang and GCC
    # (clang-cl included) need the target feature.
    add_compile_options(-msse4.1)
endif()
# clang-cl keeps the arithmetic the guest threads run: no FMA fusion of a*b+c (MSVC does not fuse), and no float
# operation folded at compile time in the default rounding mode, since the EE, VU and GS threads run with the PS2's
# MXCSR (toward zero, DAZ). Clang folds SSE intrinsics as ordinary arithmetic; without -frounding-math it gave
# results the hardware does not (sdk-vu-aot).
if(MSVC AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/clang:-ffp-contract=off> $<$<COMPILE_LANGUAGE:C,CXX>:/clang:-frounding-math>)
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    # GCC can still fold x * 1 with dynamic rounding alone. Preserve the
    # operation so the guest FP mode also flushes subnormal VF operands.
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-ffp-contract=off> $<$<COMPILE_LANGUAGE:CXX>:-frounding-math>
        $<$<COMPILE_LANGUAGE:CXX>:-fsignaling-nans>)
elseif(APPLE AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    # VF0 broadcasts make x - 0 and x * 1 look redundant. They must still
    # execute under the VU's FP environment to flush subnormal operands.
    add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-ffp-contract=off> $<$<COMPILE_LANGUAGE:C,CXX>:-frounding-math>)
endif()

# Recompiler and analyzer: the upstream top-level build, tools only.
set(PS2N_PS2RECOMP_TOOLS_DIR "${CMAKE_BINARY_DIR}/ps2recomp-tools")
ExternalProject_Add(ps2recomp_tools
    SOURCE_DIR "${_ps2recomp}"
    BINARY_DIR "${PS2N_PS2RECOMP_TOOLS_DIR}"
    CMAKE_ARGS -DCMAKE_BUILD_TYPE=Release -DPS2X_BUILD_RUNTIME=OFF -DPS2X_BUILD_TEST=OFF -DPS2X_BUILD_STUDIO=OFF
        -DCMAKE_C_COMPILER=${CMAKE_C_COMPILER} -DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}
        "-DFETCHCONTENT_SOURCE_DIR_SSE2NEON=${_ps2n_sse2neon}"
    BUILD_COMMAND "${CMAKE_COMMAND}" --build "${PS2N_PS2RECOMP_TOOLS_DIR}" --config Release --target ps2_recomp ps2_analyzer
    INSTALL_COMMAND ""
    BUILD_ALWAYS ON
    BUILD_BYPRODUCTS "${PS2N_PS2RECOMP_TOOLS_DIR}/ps2xRecomp/ps2_recomp${CMAKE_EXECUTABLE_SUFFIX}"
        "${PS2N_PS2RECOMP_TOOLS_DIR}/ps2xAnalyzer/ps2_analyzer${CMAKE_EXECUTABLE_SUFFIX}")
set(PS2N_RECOMP_EXE "${PS2N_PS2RECOMP_TOOLS_DIR}/ps2xRecomp/ps2_recomp${CMAKE_EXECUTABLE_SUFFIX}")
set(PS2N_ANALYZER_EXE "${PS2N_PS2RECOMP_TOOLS_DIR}/ps2xAnalyzer/ps2_analyzer${CMAKE_EXECUTABLE_SUFFIX}")

# Runtime: the debug UI and verbose logs are upstream developer options.
set(PS2X_ENABLE_DEBUG_UI OFF CACHE BOOL "" FORCE)
set(PS2X_ENABLE_SCCACHE OFF CACHE BOOL "" FORCE)
set(PS2X_ENABLE_AGRESSIVE_LOGS OFF CACHE BOOL "" FORCE)
add_subdirectory("${_ps2recomp}/ps2xIOP" ps2recomp/iop EXCLUDE_FROM_ALL)
add_subdirectory("${_ps2recomp}/ps2xRuntime" ps2recomp/runtime EXCLUDE_FROM_ALL)
# The offline VU recompiler, for ps2n and the tests.
add_subdirectory("${_ps2recomp}/ps2xVu" ps2recomp/vu EXCLUDE_FROM_ALL)

include("${CMAKE_CURRENT_LIST_DIR}/PS2NativeGame.cmake")
