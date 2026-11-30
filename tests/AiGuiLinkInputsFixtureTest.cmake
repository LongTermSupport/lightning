if(NOT DEFINED SOURCE_DIR OR NOT DEFINED BUILD_DIR)
    message(FATAL_ERROR "SOURCE_DIR and BUILD_DIR are required")
endif()
if(NOT DEFINED GENERATOR OR GENERATOR STREQUAL "")
    set(GENERATOR "Ninja")
endif()

file(REMOVE_RECURSE "${BUILD_DIR}")
execute_process(
    COMMAND "${CMAKE_COMMAND}" -S "${SOURCE_DIR}" -B "${BUILD_DIR}"
        -G "${GENERATOR}"
    RESULT_VARIABLE _result
    OUTPUT_VARIABLE _output
    ERROR_VARIABLE _error)
if(NOT _result EQUAL 0)
    message(FATAL_ERROR "fixture configure failed:\n${_output}\n${_error}")
endif()

file(GLOB _snapshot "${BUILD_DIR}/ai-gui-link-inputs-*.txt")
list(LENGTH _snapshot _count)
if(NOT _count EQUAL 1)
    message(FATAL_ERROR "expected one fixture snapshot, found ${_count}")
endif()

execute_process(
    COMMAND "${CMAKE_COMMAND}" "-DLINK_FILE=${_snapshot}"
        -P "${CMAKE_CURRENT_LIST_DIR}/AiGuiLinkInputsTest.cmake"
    RESULT_VARIABLE _check
    OUTPUT_VARIABLE _check_output
    ERROR_VARIABLE _check_error)
if(_check EQUAL 0)
    message(FATAL_ERROR
        "the link-input check ignored a generator-wrapped helper:\n${_check_output}")
endif()
string(FIND "${_check_output}${_check_error}"
    "the GUI target links an inference library: whisper" _position)
if(_position EQUAL -1)
    message(FATAL_ERROR
        "the link-input check did not report whisper itself:\n${_check_output}${_check_error}")
endif()
