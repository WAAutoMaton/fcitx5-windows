include(FetchContent)

set(NATIVE_BOOST_HEADERS "" CACHE PATH "Portable Boost headers matching the installed Boost.Locale source lock")

if(NOT NATIVE_BOOST_HEADERS)
    foreach(prefix "${WINDOWS_DEPENDENCY_PREFIX}" "${CMAKE_CURRENT_LIST_DIR}/../build/deps/clang64" "${CMAKE_SYSROOT}" "$ENV{MSYSTEM_PREFIX}" "C:/msys64/clang64")
        if(EXISTS "${prefix}/include/boost/version.hpp")
            set(NATIVE_BOOST_HEADERS "${prefix}/include")
            break()
        endif()
    endforeach()
endif()
if(NOT EXISTS "${NATIVE_BOOST_HEADERS}/boost/version.hpp")
    message(FATAL_ERROR
        "Provide portable Boost headers with -DNATIVE_BOOST_HEADERS=<include directory>. "
        "No boost/version.hpp was found in the default MSYS2 prefixes.")
endif()

include("${CMAKE_CURRENT_LIST_DIR}/native-boost-version.cmake")

# Copy only portable Boost headers, never a GNU sysroot include directory.
file(COPY "${NATIVE_BOOST_HEADERS}/boost" DESTINATION "${CMAKE_BINARY_DIR}/native-headers")
FetchContent_Declare(native_boost
    URL "${NATIVE_BOOST_LOCALE_URL}"
    URL_HASH SHA256=${NATIVE_BOOST_LOCALE_SHA256}
    TIMEOUT 180 INACTIVITY_TIMEOUT 30 DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR fcitx5-messages-only)
FetchContent_MakeAvailable(native_boost)

# The archive is the upstream release tarball; SOURCE_SUBDIR keeps the default
# Boost.Locale CMake project out of the build. The custom target below builds
# only the message facets and encoding helpers used by the Windows frontend.
set(_native_boost_abs_sources "")
foreach(_native_boost_source IN LISTS NATIVE_BOOST_SOURCE_FILES)
    list(APPEND _native_boost_abs_sources "${native_boost_SOURCE_DIR}/${_native_boost_source}")
endforeach()
add_library(boost_locale STATIC ${_native_boost_abs_sources})
add_library(Boost::locale ALIAS boost_locale)
target_include_directories(boost_locale PUBLIC
    "${native_boost_SOURCE_DIR}/include" "${CMAKE_BINARY_DIR}/native-headers")
target_compile_definitions(boost_locale PUBLIC BOOST_ALL_NO_LIB BOOST_LOCALE_STATIC_LINK
    PRIVATE BOOST_LOCALE_SOURCE BOOST_LOCALE_WITH_WINAPI=1 NOMINMAX _CRT_SECURE_NO_WARNINGS)
add_library(boost_property_tree INTERFACE)
add_library(Boost::property_tree ALIAS boost_property_tree)
target_include_directories(boost_property_tree INTERFACE "${CMAKE_BINARY_DIR}/native-headers")
install(FILES "${native_boost_SOURCE_DIR}/LICENSE"
    DESTINATION licenses RENAME "Boost-${NATIVE_BOOST_VERSION}-LICENSE.txt")
