if(EXISTS "${OUTPUT_FILE}")
    return()
endif()

set(CANDIDATES
    "${LIB_DIR}/${LIB_NAME}.lib"
    "${LIB_DIR}/lib${LIB_NAME}.lib"
    "${LIB_DIR}/${LIB_NAME}.a"
    "${LIB_DIR}/lib${LIB_NAME}.a"
)

foreach(CANDIDATE IN LISTS CANDIDATES)
    if(EXISTS "${CANDIDATE}")
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E copy "${CANDIDATE}" "${OUTPUT_FILE}"
            COMMAND_ERROR_IS_FATAL ANY
        )
        return()
    endif()
endforeach()

message(FATAL_ERROR "None of the candidate libraries exist: ${CANDIDATES}")
