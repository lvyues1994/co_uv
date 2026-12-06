# FetchContent may run its patch step again on an existing checkout.
execute_process(COMMAND "${GIT}" apply --reverse --check "${PATCH_FILE}"
    RESULT_VARIABLE already_applied OUTPUT_QUIET ERROR_QUIET)
if(NOT already_applied EQUAL 0)
    execute_process(COMMAND "${GIT}" apply "${PATCH_FILE}" RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not apply dependency patch: ${PATCH_FILE}")
    endif()
endif()
