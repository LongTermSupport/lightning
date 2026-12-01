cmake_minimum_required(VERSION 3.21)
project(ai_gui_link_inputs_fixture LANGUAGES NONE)

set(AI_LINK_CASE "generator" CACHE STRING "")
set(_module "${CMAKE_CURRENT_SOURCE_DIR}/../../../cmake/AiLinkSnapshot.cmake")
include("${_module}")

add_library(benign_support INTERFACE)
add_library(benign_core INTERFACE)
target_link_libraries(benign_core INTERFACE benign_support)
add_library(benign_helper_dep INTERFACE)

set(_root lightning-matrix)
set(_dependencies benign_core)

if(AI_LINK_CASE STREQUAL "generator")
    add_library(generic_helper INTERFACE)
    target_link_libraries(generic_helper INTERFACE benign_helper_dep whisper)
    list(APPEND _dependencies $<$<NOT:$<CONFIG:None>>:generic_helper>)
elseif(AI_LINK_CASE STREQUAL "imported")
    add_library(imported_engine INTERFACE IMPORTED)
    set_target_properties(imported_engine PROPERTIES
        INTERFACE_LINK_LIBRARIES whisper)
    list(APPEND _dependencies imported_engine)
elseif(AI_LINK_CASE STREQUAL "subdir")
    add_subdirectory(subdir)
    list(APPEND _dependencies subdir_helper)
elseif(AI_LINK_CASE STREQUAL "scoped-import")
    add_subdirectory(subdir)
    list(APPEND _dependencies scoped_helper)
elseif(AI_LINK_CASE STREQUAL "missing-root")
    set(_root fixture-root)
endif()

add_library(${_root} INTERFACE)
target_link_libraries(${_root} INTERFACE ${_dependencies})

file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/link_probe.cpp"
    "int main() { return 0; }\n")
add_executable(link_probe "${CMAKE_CURRENT_BINARY_DIR}/link_probe.cpp")
target_link_libraries(link_probe PRIVATE ${_dependencies})

ai_write_link_snapshot("${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_BINARY_DIR}/ai-gui-link-inputs-$<CONFIG>.txt")
