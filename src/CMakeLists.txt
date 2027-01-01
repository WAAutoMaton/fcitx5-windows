find_package(Intl REQUIRED)
add_executable(Fcitx5
    main.cpp
    ../win32/ipc/diagnostic_log.cpp
    ../win32/ipc/skinloader.cpp
    windowsfrontend.cpp
    windowsrender.cpp
    windowsstatusmenu.cpp
    windowslogging.cpp
    windowsplugins.cpp
    windowssettings.cpp
    windowsinputmethods.cpp
    windowsdictionaries.cpp
)
include("${CMAKE_SOURCE_DIR}/cmake/native-boost.cmake")
add_library(core_i18n STATIC ../win32/i18n/settings.cpp ../win32/i18n/translator.cpp)
target_compile_definitions(core_i18n PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN BOOST_ALL_NO_LIB)
target_link_libraries(core_i18n PUBLIC Boost::locale Boost::property_tree shell32 ole32)
target_link_libraries(Fcitx5 Fcitx5::Core core_i18n Intl::Intl advapi32 secur32)
execute_process(COMMAND git rev-parse --short=12 HEAD
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    OUTPUT_VARIABLE diagnostic_build OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
target_compile_definitions(Fcitx5 PRIVATE
    FCITX5_DIAGNOSTIC_BUILD="${diagnostic_build}-${CMAKE_BUILD_TYPE}")

if (ENABLE_WINDOWS_ASCII_FALLBACK)
    target_compile_definitions(Fcitx5 PRIVATE FCITX5_WINDOWS_ASCII_FALLBACK)
endif()

target_include_directories(Fcitx5 PRIVATE "${CMAKE_SOURCE_DIR}/win32/ipc")

install(TARGETS Fcitx5 DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(FILES windowskeyboard.conf DESTINATION "${CMAKE_INSTALL_DATADIR}/fcitx5/addon")
install(FILES
    ../win32/skins/macos-default.conf
    ../win32/skins/win11-fluent.conf
    ../win32/skins/black-gold.conf
    DESTINATION "${CMAKE_INSTALL_DATADIR}/fcitx5/skins"
)

option(ENABLE_WINDOWS_STATUS_MENU_TESTS "Build isolated status-menu bridge tests" OFF)
if(ENABLE_WINDOWS_STATUS_MENU_TESTS)
    add_executable(test_windowsstatusmenu test_windowsstatusmenu.cpp windowsstatusmenu.cpp)
    target_link_libraries(test_windowsstatusmenu PRIVATE Fcitx5::Core)
    target_compile_options(test_windowsstatusmenu PRIVATE -UNDEBUG)
endif()

option(ENABLE_WINDOWS_PIPE_SERVER_TESTS "Build isolated WindowsPipeServer lifecycle tests" OFF)
if(ENABLE_WINDOWS_PIPE_SERVER_TESTS)
    add_executable(test_windowspipeserver
        test_windowspipeserver.cpp
        ../win32/ipc/diagnostic_log.cpp
        ../win32/ipc/skinloader.cpp
        windowsfrontend.cpp
        windowsrender.cpp
        windowsstatusmenu.cpp
        windowslogging.cpp
        windowsplugins.cpp
        windowssettings.cpp
        windowsinputmethods.cpp
        windowsdictionaries.cpp
    )
    target_include_directories(test_windowspipeserver PRIVATE "${CMAKE_SOURCE_DIR}/win32/ipc")
    target_link_libraries(test_windowspipeserver PRIVATE Fcitx5::Core core_i18n Intl::Intl advapi32 secur32)
    target_compile_definitions(test_windowspipeserver PRIVATE
        FCITX5_DIAGNOSTIC_BUILD="test")
    target_compile_options(test_windowspipeserver PRIVATE -UNDEBUG)
endif()
