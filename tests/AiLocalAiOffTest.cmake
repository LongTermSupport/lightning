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
        -DCMAKE_BUILD_TYPE=Release
        -DLIGHTNING_ENABLE_LOCAL_AI=OFF
        -DBUILD_TESTING=OFF
        -DENABLE_RUST_SDK_BACKEND=OFF
    RESULT_VARIABLE _result
    OUTPUT_VARIABLE _output
    ERROR_VARIABLE _error)
if(NOT _result EQUAL 0)
    message(FATAL_ERROR
        "Local-AI-OFF configure failed:\n${_output}\n${_error}")
endif()

file(GLOB_RECURSE _files
    "${BUILD_DIR}/build.ninja"
    "${BUILD_DIR}/Makefile"
    "${BUILD_DIR}/CMakeFiles/*.dir/build.make"
    "${BUILD_DIR}/CMakeFiles/*.dir/link.txt"
    "${BUILD_DIR}/CMakeCache.txt")
foreach(_file IN LISTS _files)
    file(READ "${_file}" _contents)
    string(FIND "${_contents}" "src/ai/" _position)
    if(NOT _position EQUAL -1)
        message(FATAL_ERROR
            "Local-AI-OFF configuration references src/ai in ${_file}")
    endif()
endforeach()
