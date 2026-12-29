cmake_minimum_required(VERSION 3.21)

project(SteamCdnRedirector
    VERSION 1.0.1
    DESCRIPTION "Lightweight Steam CDN redirector built with C++ and Qt Widgets"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC_SEARCH_PATHS "${CMAKE_CURRENT_SOURCE_DIR}/src/ui")

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Widgets Network WebSockets Svg Test)

qt_standard_project_setup()

add_library(steam_cdn_core STATIC
    src/core/AppPaths.h
    src/core/AppPaths.cpp
    src/core/CertificateStore.h
    src/core/CertificateStore.cpp
    src/core/HostsFile.h
    src/core/HostsFile.cpp
    src/core/Logger.h
    src/core/Logger.cpp
    src/core/SteamTokenClient.h
    src/core/SteamTokenClient.cpp
    src/core/TargetCatalog.h
    src/core/TargetCatalog.cpp
    src/core/TargetSelector.h
    src/core/TargetSelector.cpp
    src/core/HealthMonitor.h
    src/core/HealthMonitor.cpp
    src/core/RedirectServer.h
    src/core/RedirectServer.cpp
    src/core/ServiceController.h
    src/core/ServiceController.cpp
    src/core/WindowsAdmin.h
    src/core/WindowsAdmin.cpp
)
target_include_directories(steam_cdn_core PUBLIC src)
target_link_libraries(steam_cdn_core
    PUBLIC
        Qt6::Core
        Qt6::Network
        Qt6::WebSockets
        Qt6::Svg
)
if (WIN32)
    target_link_libraries(steam_cdn_core PRIVATE bcrypt crypt32 advapi32 shell32)
    target_compile_definitions(steam_cdn_core PUBLIC NOMINMAX UNICODE _UNICODE)
endif()

qt_add_executable(SteamCdnRedirector WIN32
    src/main.cpp
    src/ui/MainWindow.h
    src/ui/MainWindow.cpp
    src/ui/MainWindow.ui
    resources/resources.qrc
)
target_link_libraries(SteamCdnRedirector PRIVATE steam_cdn_core Qt6::Widgets)

if (WIN32)
    target_link_libraries(SteamCdnRedirector PRIVATE Qt6::Svg)
    # Resource compiler must be available to embed the SVG icon.
    if (NOT CMAKE_RC_COMPILER)
        enable_language(RC)
    endif()
endif()

include(CTest)
if (BUILD_TESTING)
    foreach(test_name IN ITEMS test_hosts test_target_selector test_redirect_server test_certificate_store test_token_consent)
        qt_add_executable(${test_name} tests/${test_name}.cpp)
        target_link_libraries(${test_name} PRIVATE steam_cdn_core Qt6::Test)
        add_test(NAME ${test_name} COMMAND ${test_name})
    endforeach()
endif()
