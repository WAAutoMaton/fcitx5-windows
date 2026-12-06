include(FetchContent)

if(TSF_ARCH STREQUAL "arm64")
    set(_wv2_arch "arm64")
else()
    set(_wv2_arch "x64")
endif()

set(WEBVIEW2_SDK_DIR "" CACHE PATH "Microsoft.Web.WebView2 NuGet package root")
if(NOT WEBVIEW2_SDK_DIR)
    set(_wv2_candidates
        "$ENV{USERPROFILE}/.nuget/packages/microsoft.web.webview2/1.0.3179.45"
        "$ENV{NUGET_PACKAGES}/microsoft.web.webview2/1.0.3179.45")
    if(EXISTS "$ENV{USERPROFILE}/.nuget/packages/microsoft.web.webview2")
        file(GLOB _wv2_installed LIST_DIRECTORIES true
            "$ENV{USERPROFILE}/.nuget/packages/microsoft.web.webview2/*")
        list(SORT _wv2_installed COMPARE NATURAL ORDER DESCENDING)
        list(APPEND _wv2_candidates ${_wv2_installed})
    endif()
    foreach(_candidate ${_wv2_candidates})
        if(EXISTS "${_candidate}/build/native/include/WebView2.h" AND
           EXISTS "${_candidate}/build/native/${_wv2_arch}/WebView2LoaderStatic.lib")
            file(TO_CMAKE_PATH "${_candidate}" WEBVIEW2_SDK_DIR)
            break()
        endif()
    endforeach()
endif()

if(NOT WEBVIEW2_SDK_DIR OR NOT EXISTS "${WEBVIEW2_SDK_DIR}/build/native/include/WebView2.h")
    FetchContent_Declare(webview2_sdk
        URL https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/1.0.3179.45
        URL_HASH SHA256=70BD381C5D67F97A6A80294001CDE125AB5B24B6D36098AD901D8E15EFD752D0
        TIMEOUT 180 INACTIVITY_TIMEOUT 30 DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        SOURCE_SUBDIR fcitx5-webview2-headers-only)
    FetchContent_MakeAvailable(webview2_sdk)
    set(WEBVIEW2_SDK_DIR "${webview2_sdk_SOURCE_DIR}")
endif()

add_library(webview2_static STATIC IMPORTED GLOBAL)
set_target_properties(webview2_static PROPERTIES
    IMPORTED_LOCATION "${WEBVIEW2_SDK_DIR}/build/native/${_wv2_arch}/WebView2LoaderStatic.lib"
    INTERFACE_INCLUDE_DIRECTORIES "${WEBVIEW2_SDK_DIR}/build/native/include")

if(EXISTS "${WEBVIEW2_SDK_DIR}/LICENSE.txt")
    install(FILES "${WEBVIEW2_SDK_DIR}/LICENSE.txt"
        DESTINATION licenses RENAME WebView2-LICENSE.txt)
endif()
