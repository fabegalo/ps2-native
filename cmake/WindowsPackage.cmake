# A content-free consumer exposes the exact SDK compile/link contract through
# CMake's file API; packaging never inspects a translated game or BIOS target.
if(WIN32 AND MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    add_executable(ps2n-sdk-probe EXCLUDE_FROM_ALL "${PROJECT_SOURCE_DIR}/tests/sdk_package_probe.cpp")
    target_include_directories(ps2n-sdk-probe PRIVATE "${PS2N_PS2RECOMP_DIR}/ps2xRuntime/src/lib" "${PROJECT_SOURCE_DIR}/include")
    target_link_libraries(ps2n-sdk-probe PRIVATE ps2_runtime ps2n_pcsx2_audio ps2n_sdl_pad ps2n_pcsx2_microvu ps2n_gs_host_link ps2n_content)
    target_link_options(ps2n-sdk-probe PRIVATE /FORCE:MULTIPLE)
    if(BUILD_TESTING)
        add_test(NAME package-integrity-fixtures COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/package_tests.py")
    endif()
endif()
