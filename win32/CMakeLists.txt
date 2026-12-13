cmake_minimum_required(VERSION 3.27)

# Keep the in-process TIP independent of runtimes already loaded by its host.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(NOT DEFINED CMAKE_C_COMPILER)
    set(CMAKE_C_COMPILER clang)
endif()
if(NOT DEFINED CMAKE_CXX_COMPILER)
    set(CMAKE_CXX_COMPILER clang++)
endif()

project(fcitx5-win32 VERSION 0.1.0)
enable_language(RC)

set(TSF_ARCH "" CACHE STRING "TSF target architecture (x64, x86, arm64 or arm64ec)")
set_property(CACHE TSF_ARCH PROPERTY STRINGS x64 x86 arm64 arm64ec)
set(TSF_ARM64EC_BUILD_DIR "" CACHE PATH "ARM64EC slice build directory used to link fcitx5-arm64.dll as ARM64X")
include(CheckCXXSourceCompiles)
check_cxx_source_compiles("
#if !defined(_M_ARM64EC) && !defined(__arm64ec__)
#error Expected ARM64EC compiler
#endif
int main() { static_assert(sizeof(void*) == 8); }" TSF_COMPILER_ARM64EC)
check_cxx_source_compiles("
#if defined(_M_ARM64EC) || defined(__arm64ec__) || (!defined(_M_X64) && !defined(__x86_64__))
#error Expected x64 compiler
#endif
int main() { static_assert(sizeof(void*) == 8); }" TSF_COMPILER_X64)
check_cxx_source_compiles("
#if !defined(_M_IX86) && !defined(__i386__)
#error Expected x86 compiler
#endif
int main() { static_assert(sizeof(void*) == 4); }" TSF_COMPILER_X86)
check_cxx_source_compiles("
#if !defined(_M_ARM64) && !defined(__aarch64__)
#error Expected ARM64 compiler
#endif
int main() { static_assert(sizeof(void*) == 8); }" TSF_COMPILER_ARM64)
if(TSF_COMPILER_ARM64EC)
    set(detected_tsf_arch arm64ec)
elseif(TSF_COMPILER_X64)
    set(detected_tsf_arch x64)
elseif(TSF_COMPILER_X86)
    set(detected_tsf_arch x86)
elseif(TSF_COMPILER_ARM64)
    set(detected_tsf_arch arm64)
else()
    message(FATAL_ERROR "Only x64, x86, ARM64 and ARM64EC TSF targets are supported")
endif()
if(TSF_ARCH AND NOT TSF_ARCH STREQUAL detected_tsf_arch)
    message(FATAL_ERROR "TSF_ARCH=${TSF_ARCH} disagrees with compiler target ${detected_tsf_arch}; use a separate build tree and matching VS environment")
endif()
set(TSF_ARCH "${detected_tsf_arch}" CACHE STRING "TSF target architecture (x64, x86, arm64 or arm64ec)" FORCE)
if(TSF_ARCH STREQUAL "x86")
    set(TSF_TARGET fcitx5-x86)
elseif(TSF_ARCH STREQUAL "arm64")
    set(TSF_TARGET fcitx5-arm64)
elseif(TSF_ARCH STREQUAL "arm64ec")
    set(TSF_TARGET fcitx5-arm64ec-slice)
    add_compile_definitions(_ARM64EC_)
    if(NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "GNU"
       AND NOT CMAKE_STATIC_LINKER_FLAGS MATCHES "/[Mm][Aa][Cc][Hh][Ii][Nn][Ee]:[Aa][Rr][Mm]64[Ee][Cc]")
        string(APPEND CMAKE_STATIC_LINKER_FLAGS " /MACHINE:ARM64EC")
    endif()
else()
    set(TSF_TARGET fcitx5-x86_64)
endif()

if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang"
   AND CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC"
   AND CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "GNU")
    add_compile_options(
        "$<$<COMPILE_LANGUAGE:C,CXX>:-fms-runtime-lib=static$<$<CONFIG:Debug>:_dbg>>")
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(CMAKE_CXX_STANDARD 20)

include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/native-boost.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/windows-translations.cmake")
add_subdirectory(i18n)
add_library(windows_diagnostic STATIC ipc/diagnostic_log.cpp)
target_compile_definitions(windows_diagnostic PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(windows_diagnostic PUBLIC shell32 ole32)
execute_process(COMMAND git rev-parse --short=12 HEAD
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/.."
    OUTPUT_VARIABLE diagnostic_build OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
target_compile_definitions(windows_diagnostic PRIVATE
    FCITX5_DIAGNOSTIC_BUILD="${diagnostic_build}-${CMAKE_BUILD_TYPE}")

set(TSF_DLL_IS_ARM64X FALSE)
if(NOT TSF_ARCH STREQUAL "arm64ec")
    add_subdirectory(assets)
endif()
add_subdirectory(tsf)
add_subdirectory(dll)
if(NOT TSF_ARCH STREQUAL "arm64ec")
    add_subdirectory(setup)
    if(TSF_ARCH STREQUAL "x64" OR TSF_ARCH STREQUAL "arm64")
        add_subdirectory(render)
        file(GLOB builtin_skins "${CMAKE_CURRENT_SOURCE_DIR}/skins/*.conf")
        install(FILES ${builtin_skins} DESTINATION share/fcitx5/skins)
    endif()

    enable_testing()
    add_subdirectory(tests)
endif()
