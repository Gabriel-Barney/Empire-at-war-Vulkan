# The engine's one C++ toolchain: the pinned clang-cl, lld-link and llvm-lib of toolchain\14_llvm.cmd, by full path, so a
# compiler on PATH is never used. CMakePresets.json and tools/injected_failures.py configure with this file. The standard
# library, the C runtime and the Windows SDK come from the MSVC environment dev.cmd sets up.
cmake_path(GET CMAKE_CURRENT_LIST_DIR PARENT_PATH _alamo_root)
set(ALAMO_LLVM_VERSION 22.1.8)
set(ALAMO_LLVM_DIR "${_alamo_root}/toolchain/llvm-${ALAMO_LLVM_VERSION}")
set(ALAMO_LLVM_RUNTIME_DIR "${ALAMO_LLVM_DIR}/lib/clang/22/lib/windows")
set(CMAKE_CXX_COMPILER "${ALAMO_LLVM_DIR}/bin/clang-cl.exe")
set(CMAKE_LINKER "${ALAMO_LLVM_DIR}/bin/lld-link.exe")
set(CMAKE_AR "${ALAMO_LLVM_DIR}/bin/llvm-lib.exe")
# Use Release for CMake's internal try_compile probes in non-Debug builds so slim CI toolchains
# (which omit *d.lib debug CRTs) configure cleanly without needing msvcrtd.lib.
if(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
  set(CMAKE_TRY_COMPILE_CONFIGURATION Release)
endif()
