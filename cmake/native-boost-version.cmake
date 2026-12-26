# Parse the installed Boost version and resolve its pinned Boost.Locale source.
#
# Sets in the caller scope:
#   NATIVE_BOOST_VERSION       - dotted version (e.g. 1.93.0)
#   NATIVE_BOOST_VERSION_MACRO - BOOST_VERSION macro (e.g. 109300)
#   NATIVE_BOOST_LOCALE_TAG    - boostorg/locale tag from the lock
#   NATIVE_BOOST_LOCALE_URL    - SHA256-pinned source archive URL
#   NATIVE_BOOST_LOCALE_SHA256 - expected archive SHA256
#   NATIVE_BOOST_SOURCE_FILES  - minimal message-facet source paths (relative)

if(NOT NATIVE_BOOST_HEADERS)
    message(FATAL_ERROR "NATIVE_BOOST_HEADERS must point to a directory containing boost/version.hpp")
endif()
if(NOT EXISTS "${NATIVE_BOOST_HEADERS}/boost/version.hpp")
    message(FATAL_ERROR "No boost/version.hpp in NATIVE_BOOST_HEADERS=${NATIVE_BOOST_HEADERS}")
endif()

# BOOST_VERSION is a plain decimal macro: major * 100000 + minor * 100 + patch.
file(STRINGS "${NATIVE_BOOST_HEADERS}/boost/version.hpp" _native_boost_version_line
    REGEX "^#define[ \t]+BOOST_VERSION[ \t]+[0-9]+")
if(NOT _native_boost_version_line MATCHES "^#define[ \t]+BOOST_VERSION[ \t]+([0-9]+)$")
    message(FATAL_ERROR "Could not parse BOOST_VERSION from ${NATIVE_BOOST_HEADERS}/boost/version.hpp")
endif()
set(NATIVE_BOOST_VERSION_MACRO "${CMAKE_MATCH_1}")
math(EXPR _native_boost_major "${NATIVE_BOOST_VERSION_MACRO} / 100000")
math(EXPR _native_boost_minor "(${NATIVE_BOOST_VERSION_MACRO} / 100) % 1000")
math(EXPR _native_boost_patch "${NATIVE_BOOST_VERSION_MACRO} % 100")
set(NATIVE_BOOST_VERSION "${_native_boost_major}.${_native_boost_minor}.${_native_boost_patch}")

set(_native_boost_lock "${CMAKE_CURRENT_LIST_DIR}/native-boost-lock.json")
if(NOT EXISTS "${_native_boost_lock}")
    message(FATAL_ERROR "Missing Boost.Locale source lock: ${_native_boost_lock}")
endif()
file(READ "${_native_boost_lock}" _native_boost_lock_json)
string(JSON _native_boost_schema GET "${_native_boost_lock_json}" schema)
if(NOT _native_boost_schema STREQUAL "1")
    message(FATAL_ERROR "Unsupported Boost.Locale source lock schema in ${_native_boost_lock}")
endif()
string(JSON _native_boost_entry_count LENGTH "${_native_boost_lock_json}" entries)
if(_native_boost_entry_count EQUAL 0)
    message(FATAL_ERROR "Boost.Locale source lock has no entries: ${_native_boost_lock}")
endif()
set(_native_boost_entry_found FALSE)
math(EXPR _native_boost_last "${_native_boost_entry_count} - 1")
foreach(_native_boost_index RANGE 0 ${_native_boost_last})
    string(JSON _native_boost_entry_macro GET "${_native_boost_lock_json}" entries ${_native_boost_index} boostVersionMacro)
    if(_native_boost_entry_macro STREQUAL NATIVE_BOOST_VERSION_MACRO)
        string(JSON _native_boost_entry GET "${_native_boost_lock_json}" entries ${_native_boost_index})
        string(JSON NATIVE_BOOST_LOCALE_TAG GET "${_native_boost_entry}" localeTag)
        string(JSON NATIVE_BOOST_LOCALE_URL GET "${_native_boost_entry}" url)
        string(JSON NATIVE_BOOST_LOCALE_SHA256 GET "${_native_boost_entry}" sha256)
        set(_native_boost_entry_found TRUE)
        break()
    endif()
endforeach()
if(NOT _native_boost_entry_found)
    message(FATAL_ERROR
        "No Boost.Locale source lock entry for Boost ${NATIVE_BOOST_VERSION} "
        "(BOOST_VERSION ${NATIVE_BOOST_VERSION_MACRO}). Add a verified entry with the matching "
        "boostorg/locale archive URL and SHA256 to ${_native_boost_lock}; refusing to mix "
        "Boost headers with an unverified Boost.Locale source.")
endif()
set(NATIVE_BOOST_SOURCE_FILES "")
string(JSON _native_boost_source_count LENGTH "${_native_boost_lock_json}" sourceFiles)
if(_native_boost_source_count EQUAL 0)
    message(FATAL_ERROR "Boost.Locale source lock has no sourceFiles: ${_native_boost_lock}")
endif()
math(EXPR _native_boost_source_last "${_native_boost_source_count} - 1")
foreach(_native_boost_index RANGE 0 ${_native_boost_source_last})
    string(JSON _native_boost_source_file GET "${_native_boost_lock_json}" sourceFiles ${_native_boost_index})
    list(APPEND NATIVE_BOOST_SOURCE_FILES "${_native_boost_source_file}")
endforeach()

message(STATUS "Native Boost: ${NATIVE_BOOST_VERSION} (BOOST_VERSION ${NATIVE_BOOST_VERSION_MACRO}) from ${NATIVE_BOOST_HEADERS}")
message(STATUS "Boost.Locale source: ${NATIVE_BOOST_LOCALE_TAG} (${NATIVE_BOOST_VERSION}), SHA256 ${NATIVE_BOOST_LOCALE_SHA256}")
