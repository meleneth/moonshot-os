cmake_minimum_required(VERSION 3.24)

project(moonshot_host_tests LANGUAGES CXX)

include(CTest)
include(cmake/GetCPM.cmake)

CPMAddPackage(
    NAME Catch2
    VERSION 3.7.1
    GITHUB_REPOSITORY catchorg/Catch2
    OPTIONS
        "CATCH_INSTALL_DOCS OFF"
        "CATCH_INSTALL_EXTRAS OFF"
)

add_executable(moonshot_http_pure_tests
    tests/http_pure_tests.cpp
    kernel/arp.cpp
    kernel/dhcp.cpp
    kernel/ethernet.cpp
    kernel/http_parse.cpp
    kernel/http_ingress.cpp
    kernel/http_lifecycle.cpp
    kernel/http_response_buffer.cpp
    kernel/ipv4_route.cpp
    kernel/metrics.cpp
    kernel/net_dispatch.cpp
    kernel/tcp_lifecycle.cpp
    kernel/tcp_release_lifecycle.cpp
    kernel/tcp_tx_lifecycle.cpp
    kernel/tcp_endpoint.cpp
    kernel/tcp_fsm.cpp
    kernel/tcp_segment.cpp
    kernel/udp.cpp
    kernel/udp_endpoint.cpp
)

target_compile_features(moonshot_http_pure_tests PRIVATE cxx_std_20)
target_compile_options(moonshot_http_pure_tests PRIVATE -Wall -Wextra)
target_include_directories(moonshot_http_pure_tests PRIVATE
    kernel
    shared
    third_party/sml/include
)
target_link_libraries(moonshot_http_pure_tests PRIVATE Catch2::Catch2WithMain)

list(APPEND CMAKE_MODULE_PATH "${Catch2_SOURCE_DIR}/extras")
include(Catch)
catch_discover_tests(moonshot_http_pure_tests)

add_executable(moonshot_tcp_release_lifecycle_tests
    tests/tcp_release_lifecycle_tests.cpp
    kernel/tcp_release_lifecycle.cpp
)

target_compile_features(moonshot_tcp_release_lifecycle_tests PRIVATE cxx_std_20)
target_compile_options(moonshot_tcp_release_lifecycle_tests PRIVATE -Wall -Wextra)
target_include_directories(moonshot_tcp_release_lifecycle_tests PRIVATE
    kernel
    third_party/sml/include
)
target_link_libraries(moonshot_tcp_release_lifecycle_tests PRIVATE Catch2::Catch2WithMain)

catch_discover_tests(moonshot_tcp_release_lifecycle_tests)

add_executable(moonshot_progress_tests
    tests/progress_tests.cpp
    kernel/progress.cpp
)

target_compile_features(moonshot_progress_tests PRIVATE cxx_std_20)
target_compile_options(moonshot_progress_tests PRIVATE -Wall -Wextra)
target_include_directories(moonshot_progress_tests PRIVATE
    kernel
    shared
)
target_link_libraries(moonshot_progress_tests PRIVATE Catch2::Catch2WithMain)

catch_discover_tests(moonshot_progress_tests)

add_executable(moonshot_task_pump_tests
    tests/task_pump_tests.cpp
    kernel/http_lifecycle.cpp
    kernel/task_pump.cpp
)

target_compile_features(moonshot_task_pump_tests PRIVATE cxx_std_20)
target_compile_options(moonshot_task_pump_tests PRIVATE -Wall -Wextra)
target_include_directories(moonshot_task_pump_tests PRIVATE
    kernel
    shared
)
target_link_libraries(moonshot_task_pump_tests PRIVATE Catch2::Catch2WithMain)

catch_discover_tests(moonshot_task_pump_tests)
