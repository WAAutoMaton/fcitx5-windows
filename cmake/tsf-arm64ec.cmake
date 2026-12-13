set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR ARM64EC)
set(CMAKE_C_COMPILER_TARGET arm64ec-pc-windows-msvc)
set(CMAKE_CXX_COMPILER_TARGET arm64ec-pc-windows-msvc)
# CMake's Windows-Clang GNU frontend omits softintrin.lib (unlike Windows-MSVC)
# and expands CMAKE_MSVC_RUNTIME_LIBRARY via -Xclang --dependent-lib rather than
# -fms-runtime-lib, so compiler checks and links need softintrin explicitly for
# ARM64EC UCRT symbols such as _mm_getcsr/_mm_setcsr.
set(CMAKE_EXE_LINKER_FLAGS_INIT "-lsoftintrin")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "-lsoftintrin")
set(CMAKE_MODULE_LINKER_FLAGS_INIT "-lsoftintrin")
set(TSF_ARCH arm64ec CACHE STRING "TSF target architecture")
