cmake_minimum_required(VERSION 3.21)
project(ai_gui_link_inputs_fixture LANGUAGES NONE)

add_library(generic_helper INTERFACE)
target_link_libraries(generic_helper INTERFACE whisper)

add_library(lightning-matrix INTERFACE)
target_link_libraries(lightning-matrix INTERFACE $<$<NOT:$<CONFIG:None>>:generic_helper>)

get_property(_targets DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    PROPERTY BUILDSYSTEM_TARGETS)
set(_snapshot "")
foreach(_target IN LISTS _targets)
    string(APPEND _snapshot "TARGET ${_target}\n")
    string(APPEND _snapshot
        "LINK $<TARGET_GENEX_EVAL:${_target},$<TARGET_PROPERTY:${_target},LINK_LIBRARIES>>\n")
    string(APPEND _snapshot
        "IFACE $<TARGET_GENEX_EVAL:${_target},$<TARGET_PROPERTY:${_target},INTERFACE_LINK_LIBRARIES>>\n")
endforeach()
file(GENERATE OUTPUT
    "${CMAKE_CURRENT_BINARY_DIR}/ai-gui-link-inputs-$<CONFIG>.txt"
    CONTENT "${_snapshot}")
