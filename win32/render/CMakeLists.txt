include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/webview2.cmake")

add_executable(Fcitx5Renderer WIN32
    main.cpp
    ../ipc/skinloader.cpp
)

target_compile_definitions(Fcitx5Renderer PRIVATE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    UNICODE
    _UNICODE
)

if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    target_compile_options(Fcitx5Renderer PRIVATE
        -Wno-nonportable-include-path
        -Wno-unused-parameter)
endif()

target_include_directories(Fcitx5Renderer PRIVATE
    "${CMAKE_SOURCE_DIR}/ipc"
    "${CMAKE_CURRENT_SOURCE_DIR}"
)

target_link_libraries(Fcitx5Renderer PRIVATE
    webview2_static
    windows_diagnostic
    Boost::property_tree
    advapi32
    secur32
    user32
    gdi32
    ole32
    oleaut32
    uuid
    shell32
    shlwapi
    d3d11
    dxgi
    windowsapp
)

install(TARGETS Fcitx5Renderer DESTINATION render)
