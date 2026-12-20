cmake_minimum_required(VERSION 3.21)
include(cmake/WindowsCompiler.cmake)  # clang-cl by default on Windows x64; -DPS2N_COMPILER=msvc keeps MSVC
project(ps2-native LANGUAGES C CXX)
# The version comes from Conventional Commits (scripts/compute-version.py): CI writes VERSION; a
# development tree computes it at configure time and marks it -dev.
find_package(Python3 COMPONENTS Interpreter REQUIRED)
execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/compute-version.py" --current
    OUTPUT_VARIABLE PS2N_VERSION_LABEL OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
string(REGEX MATCH "^[0-9]+\\.[0-9]+\\.[0-9]+" PS2N_VERSION_CORE "${PS2N_VERSION_LABEL}")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")
endif()
if(APPLE)
    enable_language(OBJC)  # GLFW (raylib) and SDL3 CoreAudio, before any subdirectory
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

# Execution: PS2Recomp, unmodified (recompiler, analyzer, runtime, IOP).
include(cmake/PS2Recomp.cmake)
include(cmake/PCSX2Components.cmake)
add_library(ps2n_pcsx2_audio STATIC src/host/pcsx2_audio.cpp)
target_include_directories(ps2n_pcsx2_audio PUBLIC "${PROJECT_SOURCE_DIR}/src/host")
target_link_libraries(ps2n_pcsx2_audio PRIVATE kzspu2 ps2_runtime SDL3::SDL3-static)
# The SPU2 savestate reads PCSX2's renamed globals, so it compiles with kzspu2's flags and forced include.
if(TARGET kzspu2_flags)
    add_library(ps2n_pcsx2_audio_state OBJECT src/host/pcsx2_audio_state.cpp)
    target_include_directories(ps2n_pcsx2_audio_state PRIVATE "${PS2N_PS2RECOMP_DIR}/ps2xIOP/include")
    target_link_libraries(ps2n_pcsx2_audio_state PRIVATE kzspu2_flags)
    target_sources(ps2n_pcsx2_audio PRIVATE $<TARGET_OBJECTS:ps2n_pcsx2_audio_state>)
endif() # Windows ARM64 compiles the adapter inside the separate kzspu2 build.
add_library(ps2n_sdl_pad STATIC src/host/sdl_pad.cpp)
target_include_directories(ps2n_sdl_pad PUBLIC "${PROJECT_SOURCE_DIR}/src/host")
target_link_libraries(ps2n_sdl_pad PRIVATE ps2_runtime SDL3::SDL3-static)

include(CTest)
include(cmake/ParallelGS.cmake)

# ps2-native: content identification, disc access, the library and the
# preparation/supervision tool. No CPU, device or graphics emulation here.
add_library(ps2n_content STATIC
    src/io.cpp src/sha256.cpp src/elf.cpp src/packed_elf.cpp src/disc.cpp src/process.cpp
    src/bios.cpp src/console.cpp src/nvm.cpp src/xff.cpp
    src/frontend/content.cpp src/frontend/library.cpp src/frontend/runtime.cpp)
target_include_directories(ps2n_content PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
if(MSVC)
    target_compile_options(ps2n_content PRIVATE /W4 /permissive-)
    target_compile_options(ps2n_content PUBLIC /utf-8)
else()
    target_compile_options(ps2n_content PRIVATE -Wall -Wextra -Wpedantic)
endif()

set(PS2N_GAMES_DIR "${CMAKE_BINARY_DIR}/games" CACHE PATH "Prepared games (extracted disc, PS2Recomp config and output)")
foreach(_var IN ITEMS INCLUDE LIB LIBPATH PATH)
    set(PS2N_ENV_${_var} "$ENV{${_var}}")
endforeach()
configure_file(cmake/templates/build_environment.hpp.in generated/ps2n_build_environment.hpp @ONLY)
add_executable(ps2n tools/ps2n.cpp)
target_include_directories(ps2n PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated" "${PS2N_PS2RECOMP_DIR}/ps2xIOP/include")
target_link_libraries(ps2n PRIVATE ps2n_content ps2xVu)
add_dependencies(ps2n ps2recomp_tools)
target_compile_definitions(ps2n PRIVATE
    PS2N_VERSION="${PS2N_VERSION_LABEL}"
    PS2N_GAMES_DIR="${PS2N_GAMES_DIR}"
    PS2N_BINARY_DIR="${CMAKE_BINARY_DIR}"
    PS2N_RUNTIME_DIR="$<TARGET_FILE_DIR:ps2n>"
    PS2N_CMAKE_COMMAND="${CMAKE_COMMAND}"
    PS2N_RECOMP_EXE="${PS2N_RECOMP_EXE}"
    PS2N_ANALYZER_EXE="${PS2N_ANALYZER_EXE}"
    PS2N_EXE_SUFFIX="${CMAKE_EXECUTABLE_SUFFIX}")

# Optional host-only SDK. Ordinary builds remain offline.
if(WIN32 AND NativeAchievements_DIR)
    find_package(NativeAchievements CONFIG REQUIRED NO_DEFAULT_PATH)
endif()

# Each prepared game becomes the target ps2n-game-<id>.
include(cmake/PreparedContent.cmake)

# Desktop launcher (Qt 6 Quick). AUTO builds it only when Qt is found.
set(PS2N_LAUNCHER "AUTO" CACHE STRING "Build the ps2-native desktop launcher (Qt 6): AUTO, ON or OFF")
set_property(CACHE PS2N_LAUNCHER PROPERTY STRINGS AUTO ON OFF)
if(NOT PS2N_LAUNCHER STREQUAL "OFF")
    add_subdirectory(launcher)
endif()

if(BUILD_TESTING)
    add_test(NAME spu2 COMMAND kzspu2_test)
    add_executable(ps2n-audio-device-tests tests/audio_device_tests.cpp)
    target_link_libraries(ps2n-audio-device-tests PRIVATE ps2n_pcsx2_audio ps2_runtime kzspu2 SDL3::SDL3-static)
    target_include_directories(ps2n-audio-device-tests PRIVATE "${PS2N_PS2RECOMP_DIR}/ps2xIOP/src")
    add_test(NAME audio-device COMMAND ps2n-audio-device-tests)
    set_tests_properties(audio-device PROPERTIES ENVIRONMENT "SDL_AUDIO_DRIVER=dummy" TIMEOUT 20)

    add_executable(ps2n-spu2-pcm-tests tests/spu2_pcm_tests.cpp)
    target_link_libraries(ps2n-spu2-pcm-tests PRIVATE kzspu2 ps2n_content)
    add_test(NAME spu2-pcm COMMAND ps2n-spu2-pcm-tests)
    add_test(NAME spu2-pcm-concurrent COMMAND ps2n-spu2-pcm-tests concurrent)
    set_tests_properties(spu2-pcm-concurrent PROPERTIES TIMEOUT 15)
    if(TARGET kzspu2_avx2)
        foreach(_isa sse4 avx avx2)
            add_test(NAME spu2-pcm-${_isa} COMMAND ps2n-spu2-pcm-tests)
            set_tests_properties(spu2-pcm-${_isa} PROPERTIES ENVIRONMENT OVERRIDE_VECTOR_ISA=${_isa})
        endforeach()
    endif()
    add_executable(ps2n-ps2fp-tests tests/ps2fp_tests.cpp "${PS2N_PS2RECOMP_DIR}/ps2xRuntime/src/lib/ps2fp.cpp")
    target_include_directories(ps2n-ps2fp-tests PRIVATE "${PS2N_PS2RECOMP_DIR}/ps2xRuntime/include" "${PS2N_PS2RECOMP_DIR}/ps2xIOP/include" "${PROJECT_SOURCE_DIR}/tests")
    add_test(NAME ps2fp COMMAND ps2n-ps2fp-tests)
    add_executable(ps2n-sdk-gs-crt-tests tests/sdk_gs_crt_tests.cpp
        "${PS2N_PS2RECOMP_DIR}/ps2xTest/src/test_function_table.cpp")
    target_link_libraries(ps2n-sdk-gs-crt-tests PRIVATE ps2_runtime)
    add_test(NAME sdk-gs-crt COMMAND ps2n-sdk-gs-crt-tests)
    add_executable(ps2n-sdk-memory-card-io-tests tests/sdk_memory_card_io_tests.cpp
        "${PS2N_PS2RECOMP_DIR}/ps2xTest/src/test_function_table.cpp")
    target_include_directories(ps2n-sdk-memory-card-io-tests PRIVATE "${PS2N_PS2RECOMP_DIR}/ps2xRuntime/src/lib")
    target_link_libraries(ps2n-sdk-memory-card-io-tests PRIVATE ps2_runtime)
    ps2x_stage_ffmpeg_runtime_dlls(ps2n-sdk-memory-card-io-tests)
    add_test(NAME sdk-memory-card-io COMMAND ps2n-sdk-memory-card-io-tests "${CMAKE_BINARY_DIR}/sdk-memory-card-io-fixture")
    set_tests_properties(sdk-memory-card-io PROPERTIES TIMEOUT 30)
    add_executable(ps2n-sdk-cd-search-tests tests/sdk_cd_search_tests.cpp
        "${PS2N_PS2RECOMP_DIR}/ps2xTest/src/test_function_table.cpp")
    target_include_directories(ps2n-sdk-cd-search-tests PRIVATE "${PS2N_PS2RECOMP_DIR}/ps2xRuntime/src/lib")
    target_link_libraries(ps2n-sdk-cd-search-tests PRIVATE ps2_runtime)
    ps2x_stage_ffmpeg_runtime_dlls(ps2n-sdk-cd-search-tests)
    add_test(NAME sdk-cd-search COMMAND ps2n-sdk-cd-search-tests)
    add_executable(ps2n-sdk-gs-presentation-tests tests/sdk_gs_presentation_tests.cpp)
    target_link_libraries(ps2n-sdk-gs-presentation-tests PRIVATE ps2_runtime)
    add_test(NAME sdk-gs-presentation COMMAND ps2n-sdk-gs-presentation-tests)
    add_executable(ps2n-sdk-gs-thread-tests tests/sdk_gs_thread_tests.cpp)
    target_link_libraries(ps2n-sdk-gs-thread-tests PRIVATE ps2_runtime)
    target_include_directories(ps2n-sdk-gs-thread-tests PRIVATE "${PS2N_PS2RECOMP_DIR}/ps2xRuntime/src/lib/gs")
    add_test(NAME sdk-gs-thread COMMAND ps2n-sdk-gs-thread-tests)
    add_test(NAME sdk-ee-module-codegen COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/tests/ee_module_codegen_tests.py" "${PS2N_RECOMP_EXE}"
        "${PROJECT_SOURCE_DIR}/out/game-functional" "${CMAKE_COMMAND}" "${PS2N_PS2RECOMP_DIR}")
    add_test(NAME sdk-recompiler-incremental COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/tests/recompiler_incremental_tests.py" "${PS2N_RECOMP_EXE}"
        "${CMAKE_CURRENT_BINARY_DIR}")
    foreach(_var IN ITEMS INCLUDE LIB LIBPATH PATH)
        string(REPLACE ";" "\\;" _value "${PS2N_ENV_${_var}}")
        list(APPEND _ee_test_environment "${_var}=${_value}")
    endforeach()
    set_tests_properties(sdk-ee-module-codegen PROPERTIES ENVIRONMENT "${_ee_test_environment}")
    set(_ee_fixture "${CMAKE_BINARY_DIR}/generated/ee-aot-test")
    set(_ee_fixture_sources "")
    foreach(_kind IN ITEMS branch likely moved nested quad vector)
        if(_kind STREQUAL "branch")
            set(_identity "31827b80145d43613b620329b6905c0f84bdfc36c37c306366cd0abb23aa81af")
        elseif(_kind STREQUAL "moved")
            set(_identity "ec7210d19815a96f077eb325354ca7bc54f617c7261db69c9d06540ee52ec0ee")
        elseif(_kind STREQUAL "nested")
            set(_identity "1c5d40c5d8b6135117a4e3f27dae2fc7a7baa0822951b175884e102309906211")
        elseif(_kind STREQUAL "vector")
            set(_identity "0c482c52936b9b75068a0af2faa4b811a3db63731cf6ec10adef7a637b06d8a1")
        elseif(_kind STREQUAL "quad")
            set(_identity "299a3cf27ede21f92379109dc4bbb84818fb966ef64d4ef7805d948250603d59")
        else()
            set(_identity "5ff2957621e8b9d19861546e47cd29e747de4829bc577778a30e2a07780f2053")
        endif()
        set(_kind_sources "${_ee_fixture}/${_kind}/g/register_functions.cpp"
            "${_ee_fixture}/${_kind}/g/ee_${_identity}_sub_00200000_0x200000.cpp")
        if(_kind STREQUAL "moved")
            list(APPEND _kind_sources "${_ee_fixture}/${_kind}/g/ee_${_identity}_sub_00200010_0x200010.cpp")
        endif()
        set_source_files_properties(${_kind_sources} PROPERTIES
            INCLUDE_DIRECTORIES "${_ee_fixture}/${_kind}/g")
        list(APPEND _ee_fixture_sources ${_kind_sources} "${_ee_fixture}/${_kind}/fixture.h")
    endforeach()
    add_custom_command(OUTPUT ${_ee_fixture_sources}
        COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/ee_module_fixture.py"
            "${PS2N_RECOMP_EXE}" "${_ee_fixture}"
        DEPENDS tests/ee_module_fixture.py "${PS2N_RECOMP_EXE}"
        VERBATIM)
    add_executable(ps2n-sdk-ee-module-tests tests/sdk_ee_module_tests.cpp ${_ee_fixture_sources}
        "${PS2N_PS2RECOMP_DIR}/ps2xTest/src/test_function_table.cpp")
    add_dependencies(ps2n-sdk-ee-module-tests ps2recomp_tools)
    target_include_directories(ps2n-sdk-ee-module-tests PRIVATE "${_ee_fixture}")
    target_link_libraries(ps2n-sdk-ee-module-tests PRIVATE ps2_runtime)
    add_test(NAME sdk-ee-module COMMAND ps2n-sdk-ee-module-tests)
    add_executable(ps2n-packed-elf-tests tests/packed_elf_tests.cpp)
    target_link_libraries(ps2n-packed-elf-tests PRIVATE ps2n_content)
    add_test(NAME packed-elf COMMAND ps2n-packed-elf-tests)
    add_executable(ps2n-console-tests tests/console_session_tests.cpp
        "${PS2N_PS2RECOMP_DIR}/ps2xTest/src/test_function_table.cpp")
    target_include_directories(ps2n-console-tests PRIVATE "${PROJECT_SOURCE_DIR}/tools")
    target_link_libraries(ps2n-console-tests PRIVATE ps2_runtime ps2n_content)
    add_test(NAME console-session COMMAND ps2n-console-tests)
    set_tests_properties(console-session PROPERTIES TIMEOUT 30)
    add_executable(ps2n-xff-tests tests/xff_tests.cpp)
    target_link_libraries(ps2n-xff-tests PRIVATE ps2n_content)
    add_test(NAME xff COMMAND ps2n-xff-tests)
    add_executable(ps2n-browser-tests tests/browser_tests.cpp)
    target_link_libraries(ps2n-browser-tests PRIVATE ps2n_content)
    add_test(NAME browser-firmware COMMAND ps2n-browser-tests "${CMAKE_BINARY_DIR}/browser-nvm-fixture")
    add_executable(ps2n-sdk-function-table-tests tests/sdk_function_table_tests.cpp)
    target_include_directories(ps2n-sdk-function-table-tests PRIVATE "${PS2N_PS2RECOMP_DIR}/ps2xRecomp/include")
    add_test(NAME sdk-function-table COMMAND ps2n-sdk-function-table-tests)
    if(CMAKE_GENERATOR STREQUAL "Ninja")
        add_test(NAME prepared-content-refresh COMMAND "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/prepared_content_tests.py" "${CMAKE_COMMAND}"
            "${CMAKE_MAKE_PROGRAM}" "${PROJECT_SOURCE_DIR}/cmake/PreparedContent.cmake")
        set_tests_properties(prepared-content-refresh PROPERTIES TIMEOUT 60)
    endif()
    add_executable(ps2n-preparation-receipt-tests tests/preparation_receipt_tests.cpp)
    target_include_directories(ps2n-preparation-receipt-tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated" "${PS2N_PS2RECOMP_DIR}/ps2xIOP/include")
    target_link_libraries(ps2n-preparation-receipt-tests PRIVATE ps2n_content ps2xVu)
    add_test(NAME preparation-receipt COMMAND ps2n-preparation-receipt-tests "${PROJECT_SOURCE_DIR}/out/game-functional")
    add_executable(ps2n-vu-discover-tests tests/vu_discover_tests.cpp)
    target_include_directories(ps2n-vu-discover-tests PRIVATE "${PROJECT_SOURCE_DIR}/tools")
    target_link_libraries(ps2n-vu-discover-tests PRIVATE ps2xVu)
    add_test(NAME vu-discover COMMAND ps2n-vu-discover-tests)
    add_executable(ps2n-sdk-cd-image-tests tests/sdk_cd_image_tests.cpp)
    target_link_libraries(ps2n-sdk-cd-image-tests PRIVATE ps2_iop)
    target_include_directories(ps2n-sdk-cd-image-tests PRIVATE "${PS2N_PS2RECOMP_DIR}/ps2xIOP/src")
    add_test(NAME sdk-cd-image COMMAND ps2n-sdk-cd-image-tests)
    add_executable(ps2n-sdk-iop-rpc-tests tests/sdk_iop_rpc_tests.cpp)
    target_link_libraries(ps2n-sdk-iop-rpc-tests PRIVATE ps2_iop)
    target_include_directories(ps2n-sdk-iop-rpc-tests PRIVATE
        "${PS2N_PS2RECOMP_DIR}/ps2xIOP/tests" "${PS2N_PS2RECOMP_DIR}/ps2xIOP/src")
    add_test(NAME sdk-iop-rpc COMMAND ps2n-sdk-iop-rpc-tests)
    add_executable(ps2n-sdk-iop-aot-tests tests/sdk_iop_aot_tests.cpp)
    target_link_libraries(ps2n-sdk-iop-aot-tests PRIVATE ps2_iop)
    target_include_directories(ps2n-sdk-iop-aot-tests PRIVATE
        "${PS2N_PS2RECOMP_DIR}/ps2xIOP/tests" "${PS2N_PS2RECOMP_DIR}/ps2xIOP/src")
    add_test(NAME sdk-iop-aot COMMAND ps2n-sdk-iop-aot-tests)
    add_executable(ps2n-sdk-sio2-tests tests/sdk_sio2_tests.cpp)
    target_link_libraries(ps2n-sdk-sio2-tests PRIVATE ps2_iop)
    target_include_directories(ps2n-sdk-sio2-tests PRIVATE
        "${PS2N_PS2RECOMP_DIR}/ps2xIOP/tests" "${PS2N_PS2RECOMP_DIR}/ps2xIOP/src")
    add_test(NAME sdk-sio2 COMMAND ps2n-sdk-sio2-tests)
    add_executable(ps2n-sdk-iop-sysclib-tests tests/sdk_iop_sysclib_tests.cpp)
    target_link_libraries(ps2n-sdk-iop-sysclib-tests PRIVATE ps2_iop)
    target_include_directories(ps2n-sdk-iop-sysclib-tests PRIVATE
        "${PS2N_PS2RECOMP_DIR}/ps2xIOP/tests" "${PS2N_PS2RECOMP_DIR}/ps2xIOP/src")
    add_test(NAME sdk-iop-sysclib COMMAND ps2n-sdk-iop-sysclib-tests)
    add_executable(ps2n-sdk-magicgate-tests tests/sdk_magicgate_tests.cpp)
    target_link_libraries(ps2n-sdk-magicgate-tests PRIVATE ps2_iop)
    target_include_directories(ps2n-sdk-magicgate-tests PRIVATE
        "${PS2N_PS2RECOMP_DIR}/ps2xIOP/tests" "${PS2N_PS2RECOMP_DIR}/ps2xIOP/src")
    add_test(NAME sdk-magicgate COMMAND ps2n-sdk-magicgate-tests)
    add_executable(ps2n-sdk-card-tests tests/sdk_card_tests.cpp
        "${PS2N_PS2RECOMP_DIR}/ps2xRuntime/src/lib/Kernel/Stubs/Ps2CardImage.cpp")
    target_include_directories(ps2n-sdk-card-tests PRIVATE
        "${PS2N_PS2RECOMP_DIR}/ps2xRuntime/src/lib/Kernel")
    add_test(NAME sdk-card COMMAND ps2n-sdk-card-tests "${CMAKE_BINARY_DIR}/sdk-card-fixture")
    set(_iop_fixture "${CMAKE_BINARY_DIR}/generated/iop-aot-test")
    set(_iop_fixture_sources "${_iop_fixture}/module.cpp")
    foreach(_bucket RANGE 0 15)
        if(_bucket LESS 10)
            set(_bucket "0${_bucket}")
        endif()
        list(APPEND _iop_fixture_sources "${_iop_fixture}/ops_${_bucket}.cpp")
    endforeach()
    add_custom_command(OUTPUT ${_iop_fixture_sources} "${_iop_fixture}/fixture.h"
        BYPRODUCTS "${_iop_fixture}/fixture.irx"
        COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/iop_codegen_fixture.py"
            "${PS2N_PS2RECOMP_DIR}/ps2xIOP/tools/iop_aot.py" "${_iop_fixture}"
        DEPENDS tests/iop_codegen_fixture.py "${PS2N_PS2RECOMP_DIR}/ps2xIOP/tools/iop_aot.py"
        VERBATIM)
    add_executable(ps2n-sdk-iop-codegen-tests tests/sdk_iop_codegen_tests.cpp ${_iop_fixture_sources})
    target_include_directories(ps2n-sdk-iop-codegen-tests PRIVATE
        "${_iop_fixture}" "${PS2N_PS2RECOMP_DIR}/ps2xIOP/src")
    target_link_libraries(ps2n-sdk-iop-codegen-tests PRIVATE ps2_iop)
    add_test(NAME sdk-iop-codegen COMMAND ps2n-sdk-iop-codegen-tests)
    add_test(NAME sdk-iop-embedded COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/tests/iop_embedded_tests.py"
        "${PS2N_PS2RECOMP_DIR}/ps2xIOP/tools/iop_aot.py" "${_iop_fixture}/fixture.irx"
        "${PROJECT_SOURCE_DIR}/out/game-functional")
    add_executable(ps2n-sdk-ipu-fifo-tests tests/sdk_ipu_fifo_tests.cpp
        "${PS2N_PS2RECOMP_DIR}/ps2xRuntime/src/lib/ps2_ipu.cpp")
    target_include_directories(ps2n-sdk-ipu-fifo-tests PRIVATE "${PS2N_PS2RECOMP_DIR}/ps2xRuntime/include")
    add_test(NAME sdk-ipu-fifo COMMAND ps2n-sdk-ipu-fifo-tests)
    set_tests_properties(sdk-ipu-fifo PROPERTIES TIMEOUT 30)
    add_executable(ps2n-sdk-vu-fast-tests tests/sdk_vu_fast_tests.cpp)
    target_link_libraries(ps2n-sdk-vu-fast-tests PRIVATE ps2_runtime)
    ps2x_stage_ffmpeg_runtime_dlls(ps2n-sdk-vu-fast-tests)
    add_test(NAME sdk-vu-fast COMMAND ps2n-sdk-vu-fast-tests)
    # Offline VU recompiler: the emitter records random programs the core runs without a translation and
    # compiles them as ps2n would; the test links that C++ and runs the programs both ways.
    add_executable(ps2n-sdk-vu-aot-emit tests/sdk_vu_aot_tests.cpp)
    target_compile_definitions(ps2n-sdk-vu-aot-emit PRIVATE PS2N_VU_AOT_EMIT)
    target_link_libraries(ps2n-sdk-vu-aot-emit PRIVATE ps2_runtime ps2xVu)
    ps2x_stage_ffmpeg_runtime_dlls(ps2n-sdk-vu-aot-emit)
    set(_vu_aot_programs "")
    foreach(_index RANGE 7)
        list(APPEND _vu_aot_programs "${CMAKE_CURRENT_BINARY_DIR}/generated/sdk-vu-aot-programs-${_index}.cpp")
    endforeach()
    add_custom_command(OUTPUT ${_vu_aot_programs}
        COMMAND ps2n-sdk-vu-aot-emit "${CMAKE_CURRENT_BINARY_DIR}/generated"
        DEPENDS ps2n-sdk-vu-aot-emit
        COMMENT "Compiling VU test programs")
    add_executable(ps2n-sdk-vu-aot-tests tests/sdk_vu_aot_tests.cpp ${_vu_aot_programs})
    set_source_files_properties(${_vu_aot_programs} PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON
        COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:MSVC>:/bigobj>")
    target_link_libraries(ps2n-sdk-vu-aot-tests PRIVATE ps2_runtime)
    # Large generated functions: a few compilers at a time keep the build's memory bounded.
    set_property(GLOBAL APPEND PROPERTY JOB_POOLS ps2n_vu_aot=2)
    set_property(TARGET ps2n-sdk-vu-aot-tests PROPERTY JOB_POOL_COMPILE ps2n_vu_aot)
    ps2x_stage_ffmpeg_runtime_dlls(ps2n-sdk-vu-aot-tests)
    add_test(NAME sdk-vu-aot COMMAND ps2n-sdk-vu-aot-tests)
    add_executable(ps2n-sdk-memory-tests tests/sdk_memory_tests.cpp
        "${PS2N_PS2RECOMP_DIR}/ps2xTest/src/test_function_table.cpp")
    target_link_libraries(ps2n-sdk-memory-tests PRIVATE ps2_runtime)
    ps2x_stage_ffmpeg_runtime_dlls(ps2n-sdk-memory-tests)
    target_include_directories(ps2n-sdk-memory-tests PRIVATE "${PS2N_PS2RECOMP_DIR}/ps2xIOP/src")
    target_include_directories(ps2n-sdk-memory-tests PRIVATE "${PS2N_PS2RECOMP_DIR}/ps2xRuntime/src/lib")
    add_test(NAME sdk-memory COMMAND ps2n-sdk-memory-tests)
    add_test(NAME sdk-memory-inline COMMAND ps2n-sdk-memory-tests --vif-policy --expect-inline)
    set_tests_properties(sdk-memory-inline PROPERTIES ENVIRONMENT "PS2N_VU1_THREAD=0")
    add_test(NAME sdk-memory-worker COMMAND ps2n-sdk-memory-tests --vif-policy --expect-worker)
    set_tests_properties(sdk-memory-worker PROPERTIES ENVIRONMENT "PS2N_VU1_THREAD=1")
    add_test(NAME sdk-memory-default-worker COMMAND "${CMAKE_COMMAND}" -E env
        --unset=PS2N_VU1_THREAD $<TARGET_FILE:ps2n-sdk-memory-tests> --vif-policy --expect-worker)
    set_tests_properties(sdk-memory-inline sdk-memory-worker sdk-memory-default-worker PROPERTIES TIMEOUT 60)
    set_tests_properties(sdk-memory PROPERTIES TIMEOUT 30)
    add_executable(ps2n-sdk-call-tests tests/sdk_call_tests.cpp)
    target_include_directories(ps2n-sdk-call-tests PRIVATE "${PS2N_PS2RECOMP_DIR}/ps2xRuntime/include")
    add_test(NAME sdk-calls COMMAND ps2n-sdk-call-tests)
    add_executable(ps2n-content-tests tests/content_tests.cpp)
    target_link_libraries(ps2n-content-tests PRIVATE ps2n_content)
    add_test(NAME content COMMAND ps2n-content-tests "${CMAKE_CURRENT_BINARY_DIR}/content-tests")
endif()

include(cmake/Packaging.cmake)
