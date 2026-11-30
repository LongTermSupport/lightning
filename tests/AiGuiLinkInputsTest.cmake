if(NOT DEFINED LINK_FILE OR NOT EXISTS "${LINK_FILE}")
    message(FATAL_ERROR "GUI link-library snapshot not found: ${LINK_FILE}")
endif()

file(READ "${LINK_FILE}" _links)
if(_links STREQUAL "")
    message(FATAL_ERROR "GUI link-library snapshot is empty")
endif()
string(FIND "${_links}" "lightning-matrix" _root)
if(_root EQUAL -1)
    message(FATAL_ERROR
        "GUI link-library snapshot is not the resolved link closure:\n${_links}")
endif()

foreach(_library whisper whispercpp tesseract leptonica llama ggml bergamot
        marian ctranslate lightning-ai-runtime-sdk)
    string(FIND "${_links}" "${_library}" _position)
    if(NOT _position EQUAL -1)
        message(FATAL_ERROR
            "the GUI target links an inference library: ${_library}\n${_links}")
    endif()
endforeach()
