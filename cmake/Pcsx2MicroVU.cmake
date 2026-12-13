# VU0/VU1 JIT: PCSX2's microVU and x86 emitter from the locked tree in _pcsx2 (set by PCSX2Components.cmake), plus our
# glue in src/host. x86-64 only; ps2n_pcsx2_microvu is an empty interface elsewhere and the vu_pcsx2 interpreter runs.
# shortcut: MSVC x64 only for now (the glue reserves code memory with VirtualAlloc); GCC/Clang x64 need an mmap
# reservation and -msse4.1.
add_library(ps2n_pcsx2_microvu INTERFACE)
if(NOT (MSVC AND NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "^(x64|AMD64)$"))
    return()
endif()

set(_emitter "${_pcsx2}/common/emitter")
add_library(ps2n_pcsx2_microvu_impl STATIC
    "${_pcsx2}/pcsx2/x86/microVU.cpp"
    ${_emitter}/bmi.cpp ${_emitter}/fpu.cpp ${_emitter}/groups.cpp ${_emitter}/jmp.cpp ${_emitter}/legacy.cpp
    ${_emitter}/legacy_sse.cpp ${_emitter}/movs.cpp ${_emitter}/simd.cpp ${_emitter}/x86emitter.cpp
    "${_pcsx2}/3rdparty/fmt/src/format.cc"
    "${PROJECT_SOURCE_DIR}/src/host/pcsx2_microvu.cpp")
set_target_properties(ps2n_pcsx2_microvu_impl PROPERTIES UNITY_BUILD OFF)
target_compile_features(ps2n_pcsx2_microvu_impl PRIVATE cxx_std_20)
target_compile_definitions(ps2n_pcsx2_microvu_impl PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS
    _M_X86=1 __SSE4_1__=1)
target_include_directories(ps2n_pcsx2_microvu_impl PRIVATE "${PROJECT_SOURCE_DIR}/src/host" "${_pcsx2}/pcsx2" "${_pcsx2}"
    "${_pcsx2}/3rdparty/fmt/include" "${_pcsx2}/3rdparty/fast_float/include" "${_pcsx2}/3rdparty/rapidjson/include"
    "${_pcsx2}/3rdparty/xbyak" "${_pcsx2}/3rdparty/zydis/include" "${_pcsx2}/3rdparty/include")
# The prefix renames PCSX2's VU types and globals away from vu_pcsx2's trimmed copies in ps2_runtime.
target_compile_options(ps2n_pcsx2_microvu_impl PRIVATE /Zc:preprocessor /permissive- /utf-8 /W0
    "/FI${PROJECT_SOURCE_DIR}/src/host/pcsx2_microvu_prefix.h")
# PCSX2's include paths come first; only the unique bridge and runtime/ps2_vu1.h contract are used from the SDK.
target_include_directories(ps2n_pcsx2_microvu_impl PRIVATE "${PROJECT_SOURCE_DIR}/external/ps2recomp/ps2xRuntime/src/lib")
target_include_directories(ps2n_pcsx2_microvu_impl PRIVATE "${PROJECT_SOURCE_DIR}/external/ps2recomp/ps2xRuntime/include")
target_include_directories(ps2n_pcsx2_microvu_impl PRIVATE "${PROJECT_SOURCE_DIR}/external/ps2recomp/ps2xIOP/include")
target_link_libraries(ps2n_pcsx2_microvu INTERFACE ps2n_pcsx2_microvu_impl)
# PCSX2's VMManager::EMU_THREAD_STACK_SIZE is 2 MiB: microVU compiles branches recursively.
# std::thread on Windows inherits the executable's stack reserve.
target_link_options(ps2n_pcsx2_microvu INTERFACE /STACK:2097152)
target_compile_definitions(ps2n_pcsx2_microvu INTERFACE PS2N_HAVE_MICROVU=1)
