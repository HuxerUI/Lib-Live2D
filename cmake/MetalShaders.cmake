set(_shader_source "${LIVE2D_CUBISM_NATIVE_ROOT}/Framework/src/Rendering/Metal/Shaders")
set(_override_blend_funcs "${CMAKE_CURRENT_LIST_DIR}/../src/apple/shaders/BlendShaderFuncs.h")
set(_shader_stage "${CMAKE_CURRENT_BINARY_DIR}/cubism-metal-src")
set(_shader_air_dir "${CMAKE_CURRENT_BINARY_DIR}/cubism-metal-air")
set(_shader_metallib "${CMAKE_CURRENT_BINARY_DIR}/cubism-metal-air/live2d_metal.metallib")
set(_shader_header "${CMAKE_CURRENT_BINARY_DIR}/live2d-generated/embedded_metal_library.h")

set(_metal_units
    MetalShaders
    VertShaderSrcBlend
    VertShaderSrcMaskedBlend
    FragShaderSrcBlend
    FragShaderSrcMaskBlend
    FragShaderSrcMaskInvertedBlend
    FragShaderSrcPremultipliedAlphaBlend
    FragShaderSrcMaskPremultipliedAlphaBlend
    FragShaderSrcMaskInvertedPremultipliedAlphaBlend
)

set(_metal_headers
    MetalShaderTypes.h
    BlendShaderStructs.h
    BlendShaderFuncs.h
)

set(_staged_headers
    "${_shader_stage}/MetalShaderTypes.h"
    "${_shader_stage}/BlendShaderStructs.h"
    "${_shader_stage}/BlendShaderFuncs.h"
)

add_custom_command(
    OUTPUT ${_staged_headers}
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_shader_stage}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_shader_source}/MetalShaderTypes.h" "${_shader_stage}/MetalShaderTypes.h"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_shader_source}/BlendShaderStructs.h" "${_shader_stage}/BlendShaderStructs.h"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_override_blend_funcs}" "${_shader_stage}/BlendShaderFuncs.h"
    DEPENDS
        "${_shader_source}/MetalShaderTypes.h"
        "${_shader_source}/BlendShaderStructs.h"
        "${_override_blend_funcs}"
    VERBATIM
)

# Probe whether the offline Metal compiler is installed (Xcode 26+ ships MetalToolchain as an optional download).
execute_process(
    COMMAND xcrun -sdk "${PLATFORM_NAME}" metal --version
    RESULT_VARIABLE _metal_probe_status
    OUTPUT_QUIET
    ERROR_QUIET
)

if (_metal_probe_status EQUAL 0)
    set(_air_outputs)
    foreach (_unit IN LISTS _metal_units)
        set(_staged_metal "${_shader_stage}/${_unit}.metal")
        set(_air_file "${_shader_air_dir}/${_unit}.air")
        add_custom_command(
            OUTPUT "${_air_file}"
            BYPRODUCTS "${_staged_metal}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${_shader_stage}" "${_shader_air_dir}"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_shader_source}/${_unit}.metal" "${_staged_metal}"
            COMMAND xcrun -sdk "${PLATFORM_NAME}" metal -c "${_staged_metal}" -o "${_air_file}"
            DEPENDS "${_shader_source}/${_unit}.metal" ${_staged_headers}
            VERBATIM
        )
        list(APPEND _air_outputs "${_air_file}")
    endforeach ()

    add_custom_command(
        OUTPUT "${_shader_metallib}"
        COMMAND xcrun -sdk "${PLATFORM_NAME}" metallib ${_air_outputs} -o "${_shader_metallib}"
        DEPENDS ${_air_outputs}
        VERBATIM
    )

    add_custom_command(
        OUTPUT "${_shader_header}"
        COMMAND "${CMAKE_COMMAND}"
            -DMODE=METALLIB
            "-DINPUT=${_shader_metallib}"
            "-DOUTPUT=${_shader_header}"
            -P "${CMAKE_CURRENT_LIST_DIR}/GenerateMetalHeader.cmake"
        DEPENDS "${_shader_metallib}" "${CMAKE_CURRENT_LIST_DIR}/GenerateMetalHeader.cmake"
        VERBATIM
    )
else ()
    message(STATUS "Live2D: offline Metal compiler unavailable; embedding preprocessed MSL source for runtime MTLLibrary compilation")
    set(_staged_units)
    foreach (_unit IN LISTS _metal_units)
        set(_staged_metal "${_shader_stage}/${_unit}.metal")
        add_custom_command(
            OUTPUT "${_staged_metal}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${_shader_stage}"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_shader_source}/${_unit}.metal" "${_staged_metal}"
            DEPENDS "${_shader_source}/${_unit}.metal"
            VERBATIM
        )
        list(APPEND _staged_units "${_staged_metal}")
    endforeach ()

    string(REPLACE ";" "," _headers_arg "${_metal_headers}")
    string(REPLACE ";" "," _units_arg "${_metal_units}")
    add_custom_command(
        OUTPUT "${_shader_header}"
        COMMAND "${CMAKE_COMMAND}"
            -DMODE=SOURCE
            "-DSTAGE_DIR=${_shader_stage}"
            "-DHEADERS=${_headers_arg}"
            "-DUNITS=${_units_arg}"
            "-DOUTPUT=${_shader_header}"
            -P "${CMAKE_CURRENT_LIST_DIR}/GenerateMetalHeader.cmake"
        DEPENDS ${_staged_headers} ${_staged_units} "${CMAKE_CURRENT_LIST_DIR}/GenerateMetalHeader.cmake"
        VERBATIM
    )
endif ()

add_custom_target(live2d_metal_shaders DEPENDS "${_shader_header}")
add_dependencies(Framework live2d_metal_shaders)
if (TARGET huxerui_live2d)
    add_dependencies(huxerui_live2d live2d_metal_shaders)
endif ()
target_include_directories(Framework PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/live2d-generated")
