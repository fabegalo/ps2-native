# Included before project(). A new Windows x64 tree compiles with clang-cl from the pinned official LLVM (deps.lock.json,
# windows_alpha_tools.llvm), installed once by scripts/setup-llvm.ps1 into out/dependencies/toolchains. It compiles the
# same generated code 2-3x faster than MSVC with byte-identical PS2 results; -frounding-math keeps the guest MXCSR rules
# (cmake/PS2Recomp.cmake). MSVC stays available: configure with -DPS2N_COMPILER=msvc. The two compilers do not mix in
# one tree (member functions returning __m128i differ in ABI), and a configured tree keeps the compiler it has.
# Visual Studio generators pick their toolset themselves (-T ClangCL selects clang-cl there).
if(NOT CMAKE_HOST_WIN32 OR CMAKE_GENERATOR MATCHES "^Visual Studio" OR DEFINED CMAKE_C_COMPILER OR DEFINED CMAKE_CXX_COMPILER
   OR DEFINED ENV{CC} OR DEFINED ENV{CXX})
    return()
endif()
set(PS2N_COMPILER "clang-cl" CACHE STRING "Windows compiler for a new x64 build tree: clang-cl (pinned LLVM) or msvc")
set_property(CACHE PS2N_COMPILER PROPERTY STRINGS clang-cl msvc)
set(_ps2n_target "$ENV{VSCMD_ARG_TGT_ARCH}")
if(NOT _ps2n_target)
    set(_ps2n_target "$ENV{PROCESSOR_ARCHITECTURE}")
endif()
if(NOT PS2N_COMPILER STREQUAL "clang-cl" OR NOT _ps2n_target MATCHES "^(x64|AMD64)$")
    return()  # MSVC; Windows ARM64 keeps MSVC
endif()
file(READ "${CMAKE_CURRENT_LIST_DIR}/../deps.lock.json" _ps2n_lock)
foreach(_field version url sha256)
    string(JSON _ps2n_llvm_${_field} GET "${_ps2n_lock}" windows_alpha_tools llvm ${_field})
endforeach()
string(JSON _ps2n_count LENGTH "${_ps2n_lock}" windows_alpha_tools llvm members)
math(EXPR _ps2n_last "${_ps2n_count} - 1")
set(_ps2n_members "")
foreach(_index RANGE ${_ps2n_last})
    string(JSON _member GET "${_ps2n_lock}" windows_alpha_tools llvm members ${_index})
    list(APPEND _ps2n_members "${_member}")
endforeach()
list(JOIN _ps2n_members "," _ps2n_members)
set(_ps2n_dependencies "${CMAKE_CURRENT_LIST_DIR}/../out/dependencies")
cmake_path(NORMAL_PATH _ps2n_dependencies)
execute_process(COMMAND "$ENV{SystemRoot}/System32/WindowsPowerShell/v1.0/powershell.exe" -NoProfile -NonInteractive
        -ExecutionPolicy Bypass -File "${CMAKE_CURRENT_LIST_DIR}/../scripts/setup-llvm.ps1"
        -ToolchainRoot "${_ps2n_dependencies}/toolchains" -CacheDirectory "${_ps2n_dependencies}"
        -Version "${_ps2n_llvm_version}" -Url "${_ps2n_llvm_url}" -Sha256 "${_ps2n_llvm_sha256}" -Members "${_ps2n_members}"
    RESULT_VARIABLE _ps2n_result)
if(NOT _ps2n_result EQUAL 0)
    message(FATAL_ERROR "The pinned LLVM ${_ps2n_llvm_version} could not be installed; retry, or configure with -DPS2N_COMPILER=msvc")
endif()
set(_ps2n_llvm "${_ps2n_dependencies}/toolchains/llvm-${_ps2n_llvm_version}-x64/bin")
set(CMAKE_C_COMPILER "${_ps2n_llvm}/clang-cl.exe" CACHE FILEPATH "C compiler")
set(CMAKE_CXX_COMPILER "${_ps2n_llvm}/clang-cl.exe" CACHE FILEPATH "C++ compiler")
set(CMAKE_LINKER "${_ps2n_llvm}/lld-link.exe" CACHE FILEPATH "Linker")
set(CMAKE_AR "${_ps2n_llvm}/llvm-lib.exe" CACHE FILEPATH "Archiver")
set(CMAKE_MT "${_ps2n_llvm}/llvm-mt.exe" CACHE FILEPATH "Manifest tool")
