function(moonshot_require_freestanding_toolchain)
    execute_process(
        COMMAND "${CMAKE_CXX_COMPILER}" -dumpmachine
        RESULT_VARIABLE moonshot_dumpmachine_result
        OUTPUT_VARIABLE moonshot_dumpmachine_output
        ERROR_VARIABLE moonshot_dumpmachine_error
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_STRIP_TRAILING_WHITESPACE
    )

    if(NOT moonshot_dumpmachine_result EQUAL 0)
        message(FATAL_ERROR
            "Unable to query compiler target with -dumpmachine: "
            "${moonshot_dumpmachine_error}"
        )
    endif()

    string(TOLOWER "${moonshot_dumpmachine_output}" moonshot_compiler_target)
    if(NOT moonshot_compiler_target MATCHES "^(x86_64|amd64)(-|$)")
        message(FATAL_ERROR
            "Moonshot freestanding ELFs require an x86_64 compiler target; "
            "compiler reports '${moonshot_dumpmachine_output}'"
        )
    endif()

    if(CMAKE_CXX_COMPILER_TARGET)
        string(TOLOWER "${CMAKE_CXX_COMPILER_TARGET}" moonshot_cmake_compiler_target)
        if(NOT moonshot_cmake_compiler_target MATCHES "^(x86_64|amd64)(-|$)")
            message(FATAL_ERROR
                "Moonshot freestanding ELFs require CMAKE_CXX_COMPILER_TARGET to be x86_64; "
                "got '${CMAKE_CXX_COMPILER_TARGET}'"
            )
        endif()
    endif()

    if(CMAKE_HOST_SYSTEM_NAME MATCHES "^(MSYS|MINGW|CYGWIN)$"
            AND CMAKE_CXX_COMPILER MATCHES "^/usr/bin/(g\\+\\+|c\\+\\+)(\\.exe)?$")
        message(FATAL_ERROR
            "Moonshot freestanding ELFs must not be built with the MSYS /usr/bin/g++ compiler; "
            "use an x86_64 ELF-capable toolchain instead"
        )
    endif()

    file(WRITE
        "${CMAKE_BINARY_DIR}/CMakeFiles/moonshot_freestanding_toolchain_check.cpp"
        "int moonshot_freestanding_toolchain_check() { return 0; }\n"
    )

    set(moonshot_required_freestanding_flags
        -mcmodel=kernel
        -fno-pic
        -fno-PIC
        -fno-pie
        -fno-PIE
        -ffreestanding
        -fno-exceptions
        -fno-rtti
    )

    moonshot_check_compiler_accepts_flags(
        "kernel code model"
        ${moonshot_required_freestanding_flags}
    )
    moonshot_check_compiler_accepts_flags(
        "non-PIC/non-PIE code generation"
        -fno-pic
        -fno-PIC
        -fno-pie
        -fno-PIE
    )
endfunction()

function(moonshot_check_compiler_accepts_flags moonshot_description)
    set(moonshot_flags ${ARGN})
    string(MAKE_C_IDENTIFIER "${moonshot_description}" moonshot_check_name)
    set(moonshot_try_compile_bindir "${CMAKE_BINARY_DIR}/CMakeFiles/moonshot_try_compile_${moonshot_check_name}")

    file(REMOVE_RECURSE "${moonshot_try_compile_bindir}")

    try_compile(
        moonshot_compile_result
        "${moonshot_try_compile_bindir}"
        "${CMAKE_BINARY_DIR}/CMakeFiles/moonshot_freestanding_toolchain_check.cpp"
        CMAKE_FLAGS
            "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
            "-DCMAKE_CXX_COMPILER_TARGET=${CMAKE_CXX_COMPILER_TARGET}"
            "-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY"
        COMPILE_DEFINITIONS
            ${moonshot_flags}
        OUTPUT_VARIABLE moonshot_try_compile_output
    )

    if(NOT moonshot_compile_result)
        string(REPLACE ";" " " moonshot_flags_text "${moonshot_flags}")
        string(STRIP "${moonshot_try_compile_output}" moonshot_try_compile_output)
        set(moonshot_toolchain_hint "")
        if(moonshot_description STREQUAL "kernel code model"
                AND moonshot_try_compile_output MATCHES "code model kernel does not support PIC mode")
            set(moonshot_toolchain_hint
                "\nDetected a forced-PIE host compiler default: this compiler still emits PIC/PIE for -mcmodel=kernel.\nMoonshot freestanding ELFs require a non-PIE-capable x86_64 ELF cross compiler/toolchain."
            )
        endif()
        message(FATAL_ERROR
            "Moonshot freestanding ELFs require compiler support for "
            "${moonshot_description} (${moonshot_flags_text}).\n"
            "Compiler diagnostics:\n${moonshot_try_compile_output}"
            "${moonshot_toolchain_hint}"
        )
    endif()
endfunction()
