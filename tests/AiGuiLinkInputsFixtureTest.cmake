if(NOT DEFINED SOURCE_DIR OR NOT DEFINED BUILD_DIR)
    message(FATAL_ERROR "SOURCE_DIR and BUILD_DIR are required")
endif()
if(NOT DEFINED GENERATOR OR GENERATOR STREQUAL "")
    set(GENERATOR "Ninja")
endif()

foreach(_case IN ITEMS generator imported subdir scoped-import missing-root)
    set(_build_dir "${BUILD_DIR}/${_case}")
    file(REMOVE_RECURSE "${_build_dir}")
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -S "${SOURCE_DIR}" -B "${_build_dir}"
            -G "${GENERATOR}" "-DAI_LINK_CASE=${_case}"
        RESULT_VARIABLE _configure
        OUTPUT_VARIABLE _configure_output
        ERROR_VARIABLE _configure_error)
    if(NOT _configure EQUAL 0)
        message(FATAL_ERROR
            "fixture ${_case} configure failed:\n${_configure_output}\n${_configure_error}")
    endif()

    file(GLOB _snapshot "${_build_dir}/ai-gui-link-inputs-*.txt")
    list(LENGTH _snapshot _count)
    if(NOT _count EQUAL 1)
        message(FATAL_ERROR
            "fixture ${_case}: expected one snapshot, found ${_count}")
    endif()

    execute_process(
        COMMAND "${CMAKE_COMMAND}" "-DLINK_FILE=${_snapshot}"
            "-DBUILD_DIR=${_build_dir}" "-DTARGET=link_probe"
            -P "${CMAKE_CURRENT_LIST_DIR}/AiGuiLinkInputsTest.cmake"
        RESULT_VARIABLE _check
        OUTPUT_VARIABLE _check_output
        ERROR_VARIABLE _check_error)
    if(_check EQUAL 0)
        message(FATAL_ERROR
            "fixture ${_case}: the link-input check passed:\n${_check_output}")
    endif()

    set(_message "${_check_output}${_check_error}")
    if(_case STREQUAL "missing-root")
        string(FIND "${_message}" "no lightning-matrix record" _position)
        if(_position EQUAL -1)
            message(FATAL_ERROR
                "fixture ${_case}: the check did not reject the missing root:\n${_message}")
        endif()
    else()
        string(FIND "${_message}"
            "the GUI target links an inference library: whisper" _position)
        if(_position EQUAL -1)
            message(FATAL_ERROR
                "fixture ${_case}: the check did not report whisper:\n${_message}")
        endif()
    endif()
endforeach()
