# SPU2 only; video and EE/IOP execution remain in the pinned PS2Recomp.
# kzspu2 (PCSX2's SPU2 with KillzoneRecomp's IOP shims) is built here rather than through its MSVC-only
# CMakeLists, so the same locked sources compile with the project's clang on x64 and ARM64.
set(_pcsx2 "${PROJECT_SOURCE_DIR}/external/pcsx2")
set(_kzspu2 "${PROJECT_SOURCE_DIR}/external/pcsx2-components/kzspu2")
find_package(Python3 COMPONENTS Interpreter REQUIRED)
execute_process(COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/scripts/fetch-pcsx2-components.py" --check
    RESULT_VARIABLE _device_check)
if(NOT _device_check EQUAL 0)
    message(FATAL_ERROR "PCSX2 device sources are missing or modified; see verification output above")
endif()

include("${CMAKE_CURRENT_LIST_DIR}/Kzspu2.cmake")

add_executable(kzspu2_test "${_kzspu2}/test/kzspu2_test.cpp")
target_link_libraries(kzspu2_test PRIVATE kzspu2)
target_compile_features(kzspu2_test PRIVATE cxx_std_20)
target_compile_definitions(kzspu2_test PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)

# Host audio output and DualShock 2 input: SDL3 (Zlib) at its latest stable release (3.4.22), audio and gamepad subsystems.
execute_process(COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/scripts/fetch-pcsx2-components.py"
    --group host_libraries --check RESULT_VARIABLE _host_check)
if(NOT _host_check EQUAL 0)
    message(FATAL_ERROR "Pinned host libraries missing or modified; run scripts/fetch-pcsx2-components.py --group host_libraries")
endif()
foreach(_option SHARED TEST_LIBRARY INSTALL VIDEO GPU RENDER CAMERA SENSOR POWER DIALOG TRAY)
    set(SDL_${_option} OFF CACHE BOOL "" FORCE)
endforeach()
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_AUDIO ON CACHE BOOL "" FORCE)
foreach(_option JOYSTICK HAPTIC HIDAPI)
    set(SDL_${_option} ON CACHE BOOL "" FORCE)
endforeach()
set(SDL_UNIX_CONSOLE_BUILD ON CACHE BOOL "" FORCE)
# Pinned SDL headers must precede a host SDL installation (notably Homebrew).
add_subdirectory("${PROJECT_SOURCE_DIR}/external/sdl3" sdl3 EXCLUDE_FROM_ALL)
# SDL 3.4.22 inherits C++20 and opts into CMP0155, but its C++ sources use headers only: no clang-scan-deps (the
# pinned LLVM subset has none). Ninja still tracks headers via compiler depfiles.
set_property(TARGET SDL3-static PROPERTY CXX_SCAN_FOR_MODULES OFF)
