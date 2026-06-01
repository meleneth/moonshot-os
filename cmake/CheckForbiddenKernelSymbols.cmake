if(NOT DEFINED MOONSHOT_KERNEL_ELF)
    message(FATAL_ERROR "MOONSHOT_KERNEL_ELF is required")
endif()

if(NOT DEFINED MOONSHOT_NM)
    set(MOONSHOT_NM nm)
endif()

execute_process(
    COMMAND "${MOONSHOT_NM}" -C -u "${MOONSHOT_KERNEL_ELF}"
    RESULT_VARIABLE moonshot_nm_result
    OUTPUT_VARIABLE moonshot_nm_output
    ERROR_VARIABLE moonshot_nm_error
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_STRIP_TRAILING_WHITESPACE
)

if(NOT moonshot_nm_result EQUAL 0)
    message(FATAL_ERROR
        "Unable to inspect kernel undefined symbols with ${MOONSHOT_NM}: "
        "${moonshot_nm_error}"
    )
endif()

set(moonshot_forbidden_symbol_pattern
    "(^|\n)[^\n]*(malloc|free|operator new|operator delete|__cxa_throw|__cxa_allocate_exception|__gxx_personality_v0|typeinfo|vtable|__cxa_pure_virtual)($|[^\n]*)"
)

string(REGEX MATCHALL
    "${moonshot_forbidden_symbol_pattern}"
    moonshot_forbidden_symbols
    "${moonshot_nm_output}"
)

if(moonshot_forbidden_symbols)
    string(REPLACE ";" "\n" moonshot_forbidden_symbols_text "${moonshot_forbidden_symbols}")
    message(FATAL_ERROR
        "kernel link requires forbidden runtime support:\n"
        "${moonshot_forbidden_symbols_text}"
    )
endif()
