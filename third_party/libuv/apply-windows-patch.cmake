# FetchContent may run its patch step again on an existing checkout.
set(patch "${CMAKE_CURRENT_LIST_DIR}/v1.48.0-windows.patch")
execute_process(COMMAND "${GIT}" apply --reverse --check "${patch}"
    RESULT_VARIABLE already_applied OUTPUT_QUIET ERROR_QUIET)
if(NOT already_applied EQUAL 0)
    execute_process(COMMAND "${GIT}" apply "${patch}" RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not apply the Windows fixes to libuv v1.48.0")
    endif()
endif()
