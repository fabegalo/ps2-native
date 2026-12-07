# A content-free consumer exposes the exact SDK compile/link contract through
# CMake's file API; packaging never inspects a translated game or BIOS target.
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    add_executable(ps2n-sdk-probe EXCLUDE_FROM_ALL "${PROJECT_SOURCE_DIR}/tests/sdk_package_probe.cpp")
    target_include_directories(ps2n-sdk-probe PRIVATE "${PS2N_PS2RECOMP_DIR}/ps2xRuntime/src/lib" "${PROJECT_SOURCE_DIR}/include")
    target_link_libraries(ps2n-sdk-probe PRIVATE ps2_runtime ps2n_pcsx2_audio ps2n_sdl_pad ps2n_pcsx2_microvu ps2n_gs_host_link ps2n_content)
    if(MSVC)
        target_link_options(ps2n-sdk-probe PRIVATE /FORCE:MULTIPLE)
    endif()
    if(BUILD_TESTING)
        add_test(NAME package-integrity-fixtures COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/package_tests.py")
    endif()
endif()

# One build/test hook for each native distribution runner.
if(BUILD_TESTING AND TARGET ps2-native)
    add_custom_target(ps2n-release-checks DEPENDS
        ps2n ps2n-content-tests ps2_runtime kzspu2_test ps2n-spu2-pcm-tests ps2n-sdk-sio2-tests ps2n-sdk-magicgate-tests ps2n-sdk-iop-rpc-tests ps2n-sdk-card-tests ps2n-sdk-memory-card-io-tests ps2n-sdk-iop-sysclib-tests ps2n-audio-device-tests ps2n-sdk-iop-aot-tests ps2n-sdk-iop-codegen-tests ps2n-sdk-vu1-aot-tests ps2n-sdk-memory-tests
        ps2-native ps2n-launcher-fixtures ps2n-cover-tests ps2n-setup-tests ps2n-sdk-probe)
endif()

if(BUILD_TESTING AND TARGET granite-math)
    add_executable(ps2n-granite-host-tests "${PROJECT_SOURCE_DIR}/tests/granite_host_tests.cpp")
    target_link_libraries(ps2n-granite-host-tests PRIVATE granite-math granite-util)
    target_compile_features(ps2n-granite-host-tests PRIVATE cxx_std_20)
    add_test(NAME granite-host COMMAND ps2n-granite-host-tests)
    add_executable(ps2n-granite-scalar-tests "${PROJECT_SOURCE_DIR}/tests/granite_host_tests.cpp")
    target_include_directories(ps2n-granite-scalar-tests PRIVATE "${PROJECT_SOURCE_DIR}/external/parallel-gs/Granite/math")
    target_compile_definitions(ps2n-granite-scalar-tests PRIVATE PS2N_TEST_SCALAR_MUGLM=1)
    target_compile_features(ps2n-granite-scalar-tests PRIVATE cxx_std_20)
    target_link_libraries(ps2n-granite-scalar-tests PRIVATE granite-util)
    add_test(NAME granite-scalar COMMAND ps2n-granite-scalar-tests)
    if(TARGET ps2n-release-checks)
        add_dependencies(ps2n-release-checks ps2n-granite-host-tests ps2n-granite-scalar-tests)
    endif()
endif()
