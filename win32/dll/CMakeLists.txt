option(ENABLE_MODERN_TSF_CATEGORIES "Declare UIElement/immersive support for explicit system acceptance" OFF)

if(TSF_ARCH STREQUAL "arm64ec")
    add_library(${TSF_TARGET} STATIC
        main.cpp
        register.cpp
        util.cpp
    )
    target_include_directories(${TSF_TARGET} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_options(${TSF_TARGET} PRIVATE "-Wno-dll-attribute-on-redeclaration")
    target_link_libraries(${TSF_TARGET} PUBLIC tsf)
    if(ENABLE_MODERN_TSF_CATEGORIES)
        target_compile_definitions(${TSF_TARGET} PRIVATE FCITX5_MODERN_TSF_CATEGORIES)
    endif()
    return()
endif()

configure_file(resources.rc.in resources.rc @ONLY)
set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/resources.rc"
    PROPERTIES OBJECT_DEPENDS "${PROJECT_BINARY_DIR}/dll/penguin.ico")

add_library(${TSF_TARGET} SHARED
    main.cpp
    register.cpp
    util.cpp
    exports.def
    "${CMAKE_CURRENT_BINARY_DIR}/resources.rc"
)
add_dependencies(${TSF_TARGET} GenerateIco)
target_include_directories(${TSF_TARGET} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

target_compile_options(${TSF_TARGET} PRIVATE "-Wno-dll-attribute-on-redeclaration")

target_link_libraries(${TSF_TARGET} PRIVATE tsf)

if(ENABLE_MODERN_TSF_CATEGORIES)
    target_compile_definitions(${TSF_TARGET} PRIVATE FCITX5_MODERN_TSF_CATEGORIES)
endif()

if(TSF_ARCH STREQUAL "arm64" AND TSF_ARM64EC_BUILD_DIR)
    file(TO_CMAKE_PATH "${TSF_ARM64EC_BUILD_DIR}" _arm64ec_dir)
    set(_arm64ec_slice_lib "${_arm64ec_dir}/dll/fcitx5-arm64ec-slice.lib")
    set(_arm64ec_tsf_lib "${_arm64ec_dir}/tsf/tsf.lib")
    set(_arm64ec_i18n_lib "${_arm64ec_dir}/i18n/windows_i18n.lib")
    set(_arm64ec_boost_lib "${_arm64ec_dir}/boost_locale.lib")
    set(_arm64ec_diag_lib "${_arm64ec_dir}/windows_diagnostic.lib")
    foreach(_lib "${_arm64ec_slice_lib}" "${_arm64ec_tsf_lib}"
            "${_arm64ec_i18n_lib}" "${_arm64ec_boost_lib}" "${_arm64ec_diag_lib}")
        if(NOT EXISTS "${_lib}")
            message(FATAL_ERROR "Missing ARM64EC slice library required for ARM64X TSF link: ${_lib}")
        endif()
    endforeach()
    # Link native ARM64 and ARM64EC slices into a single ARM64X PE DLL so both
    # native ARM64 and Prism-emulated x64 processes can load fcitx5-arm64.dll.
    target_link_options(${TSF_TARGET} PRIVATE
        "-Wl,/MACHINE:ARM64X"
        "-Wl,/DEFARM64NATIVE:${CMAKE_CURRENT_SOURCE_DIR}/exports.def"
        "-Wl,/WHOLEARCHIVE:${_arm64ec_slice_lib}")
    target_link_libraries(${TSF_TARGET} PRIVATE
        "${_arm64ec_tsf_lib}"
        "${_arm64ec_i18n_lib}"
        "${_arm64ec_boost_lib}"
        "${_arm64ec_diag_lib}"
        softintrin)
    set_property(TARGET ${TSF_TARGET} APPEND PROPERTY LINK_DEPENDS
        "${_arm64ec_slice_lib}"
        "${_arm64ec_tsf_lib}"
        "${_arm64ec_i18n_lib}"
        "${_arm64ec_boost_lib}"
        "${_arm64ec_diag_lib}")
    set(TSF_DLL_IS_ARM64X TRUE PARENT_SCOPE)
endif()
