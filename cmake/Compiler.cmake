# The one compiler of ps2-native, the same as x360-native: the pinned official LLVM (deps.lock.json "llvm") clang and
# clang++ with lld on Windows x64/ARM64 and Linux x64/ARM64, and the selected Xcode's Apple clang on macOS. On Windows
# clang targets the MSVC ABI and takes the STL, CRT and Windows SDK from Visual Studio Build Tools (run CMake in its
# developer environment); it is not clang-cl. MSVC cl, clang-cl and GCC are not supported.
#
# Included twice. Before project(): picks the compiler for a new tree, installing the pinned LLVM into
# out/dependencies/toolchains (a tree configured with an explicit CMAKE_<LANG>_COMPILER keeps it, for example the same
# LLVM installed elsewhere). After project() (PS2N_COMPILER_CHECK): refuses any other compiler.
if(PS2N_COMPILER_CHECK)
    if(APPLE)
        if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang" OR NOT CMAKE_C_COMPILER_ID STREQUAL "AppleClang")
            message(FATAL_ERROR "ps2-native compiles on macOS only with Xcode's Apple clang, not ${CMAKE_CXX_COMPILER_ID}")
        endif()
        return()
    endif()
    file(READ "${CMAKE_CURRENT_LIST_DIR}/../deps.lock.json" _ps2n_lock)
    string(JSON _ps2n_llvm_version GET "${_ps2n_lock}" llvm version)
    foreach(_lang C CXX)
        if(NOT CMAKE_${_lang}_COMPILER_ID STREQUAL "Clang" OR NOT CMAKE_${_lang}_COMPILER_FRONTEND_VARIANT STREQUAL "GNU"
           OR NOT CMAKE_${_lang}_COMPILER_VERSION VERSION_EQUAL _ps2n_llvm_version)
            message(FATAL_ERROR "ps2-native compiles only with the pinned LLVM ${_ps2n_llvm_version} clang/clang++ "
                "(${_lang}: ${CMAKE_${_lang}_COMPILER_ID} ${CMAKE_${_lang}_COMPILER_FRONTEND_VARIANT} "
                "${CMAKE_${_lang}_COMPILER_VERSION}). MSVC cl, clang-cl and GCC are not supported; configure a new tree.")
        endif()
    endforeach()
    return()
endif()

if(CMAKE_HOST_APPLE)
    return()  # Apple clang, the default on macOS
endif()
if(CMAKE_GENERATOR MATCHES "^Visual Studio")
    message(FATAL_ERROR "Configure ps2-native with Ninja: Visual Studio generators select MSVC toolsets")
endif()
if(CMAKE_HOST_WIN32)
    set(_ps2n_arch "$ENV{VSCMD_ARG_TGT_ARCH}")
    if(NOT _ps2n_arch)
        set(_ps2n_arch "$ENV{PROCESSOR_ARCHITECTURE}")
    endif()
    set(_ps2n_exe ".exe")
    set(_ps2n_os windows)
else()
    cmake_host_system_information(RESULT _ps2n_arch QUERY OS_PLATFORM)
    set(_ps2n_exe "")
    set(_ps2n_os linux)
endif()
if(_ps2n_arch MATCHES "^(x64|AMD64|amd64|x86_64)$")
    set(_ps2n_arch x64)
elseif(_ps2n_arch MATCHES "^(arm64|ARM64|aarch64)$")
    set(_ps2n_arch arm64)
else()
    message(FATAL_ERROR "Unsupported host architecture ${_ps2n_arch}")
endif()
# Every tool and ExternalProject of this tree links with lld (lld-link on Windows), as the x360-native SDK does.
if(CMAKE_VERSION VERSION_LESS 3.29)
    message(FATAL_ERROR "ps2-native needs CMake 3.29 or newer (CMAKE_LINKER_TYPE)")
endif()
set(CMAKE_LINKER_TYPE LLD CACHE STRING "Linker of every target: lld from the pinned LLVM")
if(DEFINED CMAKE_C_COMPILER OR DEFINED CMAKE_CXX_COMPILER)
    # An explicit compiler (the same LLVM installed elsewhere); its identity and version are checked after project().
    foreach(_lang C CXX)
        get_filename_component(_ps2n_name "${CMAKE_${_lang}_COMPILER}" NAME)
        if(NOT _ps2n_name MATCHES "^clang(\\+\\+)?(-[0-9]+)?(\\.exe)?$")
            message(FATAL_ERROR "ps2-native compiles only with the pinned LLVM clang/clang++, not '${_ps2n_name}'. "
                "MSVC cl, clang-cl and GCC are not supported; configure a new tree.")
        endif()
    endforeach()
    return()
endif()
if(DEFINED ENV{CC} OR DEFINED ENV{CXX})
    message(FATAL_ERROR "Unset CC/CXX: ps2-native installs and selects its pinned LLVM itself")
endif()

file(READ "${CMAKE_CURRENT_LIST_DIR}/../deps.lock.json" _ps2n_lock)
string(JSON _ps2n_llvm_version GET "${_ps2n_lock}" llvm version)
foreach(_field url sha256)
    string(JSON _ps2n_llvm_${_field} GET "${_ps2n_lock}" llvm platforms ${_ps2n_os}-${_ps2n_arch} ${_field})
endforeach()
string(JSON _ps2n_count LENGTH "${_ps2n_lock}" llvm platforms ${_ps2n_os}-${_ps2n_arch} members)
math(EXPR _ps2n_last "${_ps2n_count} - 1")
set(_ps2n_members "")
foreach(_index RANGE ${_ps2n_last})
    string(JSON _member GET "${_ps2n_lock}" llvm platforms ${_ps2n_os}-${_ps2n_arch} members ${_index})
    list(APPEND _ps2n_members "${_member}")
endforeach()
set(_ps2n_dependencies "${CMAKE_CURRENT_LIST_DIR}/../out/dependencies")
cmake_path(NORMAL_PATH _ps2n_dependencies)
set(_ps2n_llvm "${_ps2n_dependencies}/toolchains/llvm-${_ps2n_llvm_version}-${_ps2n_arch}")
if(CMAKE_HOST_WIN32)
    list(JOIN _ps2n_members "," _ps2n_members)
    execute_process(COMMAND "$ENV{SystemRoot}/System32/WindowsPowerShell/v1.0/powershell.exe" -NoProfile -NonInteractive
            -ExecutionPolicy Bypass -File "${CMAKE_CURRENT_LIST_DIR}/../scripts/setup-llvm.ps1"
            -ToolchainRoot "${_ps2n_dependencies}/toolchains" -CacheDirectory "${_ps2n_dependencies}"
            -Version "${_ps2n_llvm_version}" -Url "${_ps2n_llvm_url}" -Sha256 "${_ps2n_llvm_sha256}"
            -Members "${_ps2n_members}" -Architecture ${_ps2n_arch}
        RESULT_VARIABLE _ps2n_result)
    if(NOT _ps2n_result EQUAL 0)
        message(FATAL_ERROR "The pinned LLVM ${_ps2n_llvm_version} could not be installed; retry")
    endif()
else()
    include("${CMAKE_CURRENT_LIST_DIR}/InstallLLVM.cmake")
    ps2n_install_llvm("${_ps2n_llvm_version}" "${_ps2n_llvm_url}" "${_ps2n_llvm_sha256}" "${_ps2n_members}" ${_ps2n_arch}
        "${_ps2n_dependencies}/toolchains" "${_ps2n_dependencies}" OFF _ps2n_llvm)
endif()
set(CMAKE_C_COMPILER "${_ps2n_llvm}/bin/clang${_ps2n_exe}" CACHE FILEPATH "C compiler")
set(CMAKE_CXX_COMPILER "${_ps2n_llvm}/bin/clang++${_ps2n_exe}" CACHE FILEPATH "C++ compiler")
set(CMAKE_AR "${_ps2n_llvm}/bin/llvm-ar${_ps2n_exe}" CACHE FILEPATH "Archiver")
if(CMAKE_HOST_WIN32)
    set(CMAKE_RC_COMPILER "${_ps2n_llvm}/bin/llvm-rc.exe" CACHE FILEPATH "Resource compiler")
    set(CMAKE_MT "${_ps2n_llvm}/bin/llvm-mt.exe" CACHE FILEPATH "Manifest tool")
else()
    set(CMAKE_RANLIB "${_ps2n_llvm}/bin/llvm-ranlib" CACHE FILEPATH "Archive indexer")
endif()
