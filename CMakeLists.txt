cmake_minimum_required(VERSION 3.24)

project(moonshot LANGUAGES CXX)

option(MOONSHOT_BUILD_FREESTANDING_ELFS "Build freestanding kernel and user ELFs" OFF)
option(MOONSHOT_BUILD_HOST_TESTS "Build hosted Catch2 tests" ON)
option(MOONSHOT_SML_TEST "Build the kernel SML smoke path" OFF)
option(MOONSHOT_TEST_BAD_KERNEL_ACCESS "Build hello.elf with the bad kernel access test path" OFF)
option(MOONSHOT_HTTP_LIFECYCLE_TEST "Build initial_web_response.elf with lifecycle test paths" OFF)

if(MOONSHOT_BUILD_FREESTANDING_ELFS)
    include(cmake/MoonshotFreestandingChecks.cmake)
    moonshot_require_freestanding_toolchain()

    set(MOONSHOT_FREESTANDING_OUTPUT_DIR "${CMAKE_SOURCE_DIR}/build")

    set(MOONSHOT_FREESTANDING_REQUIRED_COMPILE_OPTIONS
        -mcmodel=kernel
        -fno-pic
        -fno-PIC
        -fno-pie
        -fno-PIE
        -ffreestanding
        -fno-exceptions
        -fno-rtti
    )

    set(MOONSHOT_FREESTANDING_COMPILE_OPTIONS
        ${MOONSHOT_FREESTANDING_REQUIRED_COMPILE_OPTIONS}
        -fno-stack-protector
        -mno-red-zone
        -mno-mmx
        -mno-sse
        -mno-sse2
        -Wall
        -Wextra
        -O2
        -g
    )

    set(MOONSHOT_FREESTANDING_LINK_OPTIONS
        -nostdlib
        -static
        -no-pie
    )

    set(MOONSHOT_KERNEL_SOURCES
        kernel/arch/x86_64.cpp
        kernel/arp.cpp
        kernel/delay_service.cpp
        kernel/dhcp.cpp
        kernel/elf64.cpp
        kernel/ethernet.cpp
        kernel/http.cpp
        kernel/http_ingress.cpp
        kernel/http_lifecycle.cpp
        kernel/http_parse.cpp
        kernel/http_response_buffer.cpp
        kernel/ipv4_route.cpp
        kernel/jump_to_user.cpp
        kernel/main.cpp
        kernel/memory.cpp
        kernel/metrics.cpp
        kernel/mm/paging.cpp
        kernel/mm/physical_allocator.cpp
        kernel/net_device.cpp
        kernel/net_dispatch.cpp
        kernel/panic.cpp
        kernel/pci.cpp
        kernel/progress.cpp
        kernel/serial.cpp
        kernel/stack_observability.cpp
        kernel/task_pump.cpp
        kernel/tcp_endpoint.cpp
        kernel/tcp_fsm.cpp
        kernel/tcp_lifecycle.cpp
        kernel/tcp_release_lifecycle.cpp
        kernel/tcp_segment.cpp
        kernel/tcp_tx_lifecycle.cpp
        kernel/udp.cpp
        kernel/udp_endpoint.cpp
        kernel/virtio_net.cpp
    )

    if(MOONSHOT_SML_TEST)
        list(APPEND MOONSHOT_KERNEL_SOURCES kernel/sml_smoke.cpp)
    endif()

    add_executable(kernel_elf ${MOONSHOT_KERNEL_SOURCES})
    target_compile_features(kernel_elf PRIVATE cxx_std_20)
    target_compile_options(kernel_elf PRIVATE ${MOONSHOT_FREESTANDING_COMPILE_OPTIONS})
    target_compile_definitions(kernel_elf PRIVATE MOONSHOT_KERNEL_ABI)
    if(MOONSHOT_SML_TEST)
        target_compile_definitions(kernel_elf PRIVATE MOONSHOT_SML_TEST)
    endif()
    target_include_directories(kernel_elf PRIVATE
        kernel
        shared
        third_party/sml/include
    )
    target_link_options(kernel_elf PRIVATE
        ${MOONSHOT_FREESTANDING_LINK_OPTIONS}
        -T
        "${CMAKE_SOURCE_DIR}/kernel/linker.ld"
    )
    set_target_properties(kernel_elf PROPERTIES
        OUTPUT_NAME kernel
        SUFFIX .elf
        RUNTIME_OUTPUT_DIRECTORY "${MOONSHOT_FREESTANDING_OUTPUT_DIR}"
        LINK_DEPENDS "${CMAKE_SOURCE_DIR}/kernel/linker.ld"
    )
    add_custom_command(TARGET kernel_elf POST_BUILD
        COMMAND
            "${CMAKE_COMMAND}"
            "-DMOONSHOT_KERNEL_ELF=$<TARGET_FILE:kernel_elf>"
            "-DMOONSHOT_NM=${CMAKE_NM}"
            -P
            "${CMAKE_SOURCE_DIR}/cmake/CheckForbiddenKernelSymbols.cmake"
        VERBATIM
    )

    add_executable(hello_elf user/hello.cpp)
    target_compile_features(hello_elf PRIVATE cxx_std_20)
    target_compile_options(hello_elf PRIVATE ${MOONSHOT_FREESTANDING_COMPILE_OPTIONS})
    if(MOONSHOT_TEST_BAD_KERNEL_ACCESS)
        target_compile_definitions(hello_elf PRIVATE MOONSHOT_TEST_BAD_KERNEL_ACCESS)
    endif()
    target_include_directories(hello_elf PRIVATE shared)
    target_link_options(hello_elf PRIVATE
        ${MOONSHOT_FREESTANDING_LINK_OPTIONS}
        -T
        "${CMAKE_SOURCE_DIR}/user/user_linker.ld"
    )
    set_target_properties(hello_elf PROPERTIES
        OUTPUT_NAME hello
        SUFFIX .elf
        RUNTIME_OUTPUT_DIRECTORY "${MOONSHOT_FREESTANDING_OUTPUT_DIR}"
        LINK_DEPENDS "${CMAKE_SOURCE_DIR}/user/user_linker.ld"
    )

    add_executable(initial_web_response_elf user/initial_web_response.cpp)
    target_compile_features(initial_web_response_elf PRIVATE cxx_std_20)
    target_compile_options(initial_web_response_elf PRIVATE ${MOONSHOT_FREESTANDING_COMPILE_OPTIONS})
    if(MOONSHOT_HTTP_LIFECYCLE_TEST)
        target_compile_definitions(initial_web_response_elf PRIVATE MOONSHOT_HTTP_LIFECYCLE_TEST)
    endif()
    target_include_directories(initial_web_response_elf PRIVATE shared)
    target_link_options(initial_web_response_elf PRIVATE
        ${MOONSHOT_FREESTANDING_LINK_OPTIONS}
        -T
        "${CMAKE_SOURCE_DIR}/user/user_linker.ld"
    )
    set_target_properties(initial_web_response_elf PROPERTIES
        OUTPUT_NAME initial_web_response
        SUFFIX .elf
        RUNTIME_OUTPUT_DIRECTORY "${MOONSHOT_FREESTANDING_OUTPUT_DIR}"
        LINK_DEPENDS "${CMAKE_SOURCE_DIR}/user/user_linker.ld"
    )
endif()

if(MOONSHOT_BUILD_HOST_TESTS)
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
endif()
