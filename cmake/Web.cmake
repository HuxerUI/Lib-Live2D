find_program(_live2d_node node REQUIRED)
set(_live2d_project "${CMAKE_CURRENT_LIST_DIR}/..")
file(GLOB_RECURSE _web_framework_sources "${LIVE2D_CUBISM_WEB_ROOT}/Framework/src/*.ts")
file(GLOB _web_shader_sources "${LIVE2D_CUBISM_WEB_ROOT}/Framework/Shaders/WebGL/*")
set(_web_bundle "${CMAKE_CURRENT_BINARY_DIR}/live2d-web.js")
set(_web_core "${LIVE2D_CUBISM_WEB_ROOT}/Core/live2dcubismcore.js")

add_custom_command(
    OUTPUT "${_web_bundle}"
    COMMAND "${_live2d_node}" "${_live2d_project}/tools/build_web.mjs" "${LIVE2D_CUBISM_WEB_ROOT}" "${_web_bundle}"
    DEPENDS
        "${_live2d_project}/platform/web/bridge.ts"
        "${_live2d_project}/tools/build_web.mjs"
        ${_web_framework_sources}
        ${_web_shader_sources}
    VERBATIM
)
add_custom_target(live2d_web_bridge DEPENDS "${_web_bundle}")
add_dependencies(huxerui_live2d live2d_web_bridge)
target_link_options(huxerui_live2d INTERFACE "SHELL:--extern-pre-js '${_web_core}'" "SHELL:--extern-pre-js '${_web_bundle}'")
set_property(TARGET huxerui_live2d APPEND PROPERTY INTERFACE_LINK_DEPENDS "${_web_core}" "${_web_bundle}")
