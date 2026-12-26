cmake_minimum_required(VERSION 3.20)
project(huxerui_live2d_cubism_dependencies LANGUAGES CXX)

include(CubismProbe.cmake)

if (NOT LIVE2D_CUBISM_AVAILABLE)
    message(FATAL_ERROR "${LIVE2D_CUBISM_REASON}")
endif ()

if (LIVE2D_CUBISM_CORE_EXPERIMENTAL)
    message(STATUS "HuxerUI::Live2D using upstream experimental Cubism Core: ${LIVE2D_CUBISM_CORE_PATH}")
endif ()

set(_live2d_core_location "${LIVE2D_CUBISM_CORE_PATH}")
if (WIN32 AND CMAKE_BUILD_TYPE STREQUAL "Debug" AND LIVE2D_CUBISM_CORE_DEBUG_PATH AND EXISTS "${LIVE2D_CUBISM_CORE_DEBUG_PATH}")
    set(_live2d_core_location "${LIVE2D_CUBISM_CORE_DEBUG_PATH}")
elseif (APPLE AND LIVE2D_CUBISM_CORE_SLICES)
    list(LENGTH LIVE2D_CUBISM_CORE_SLICES _live2d_slice_count)
    if (_live2d_slice_count GREATER 1)
        find_program(_live2d_lipo lipo REQUIRED)
        set(_live2d_core_location "${CMAKE_CURRENT_BINARY_DIR}/libLive2DCubismCore-universal.a")
        execute_process(
                COMMAND "${_live2d_lipo}" -create ${LIVE2D_CUBISM_CORE_SLICES} -output "${_live2d_core_location}"
                RESULT_VARIABLE _live2d_lipo_status
        )
        if (NOT _live2d_lipo_status EQUAL 0)
            message(FATAL_ERROR "Failed to create universal Cubism Core archive with lipo")
        endif ()
    endif ()
endif ()

set(FRAMEWORK_SOURCE "${LIVE2D_FRAMEWORK_SOURCE}")
if (APPLE)
    enable_language(OBJCXX)
elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(OpenGL REQUIRED)
    find_package(GLEW REQUIRED)
endif ()

add_subdirectory("${LIVE2D_CUBISM_NATIVE_ROOT}/Framework" "${CMAKE_CURRENT_BINARY_DIR}/cubism-framework")
if (LIVE2D_CUBISM_DEFINITIONS)
    target_compile_definitions(Framework PUBLIC ${LIVE2D_CUBISM_DEFINITIONS})
endif ()
set_target_properties(Framework PROPERTIES
        POSITION_INDEPENDENT_CODE ON
        OUTPUT_NAME "huxerui_live2d_cubism_framework"
        ARCHIVE_OUTPUT_NAME "huxerui_live2d_cubism_framework"
        PREFIX "${CMAKE_STATIC_LIBRARY_PREFIX}"
        DEBUG_POSTFIX "")
foreach (configuration IN ITEMS RELEASE DEBUG MINSIZEREL RELWITHDEBINFO)
    set_target_properties(Framework PROPERTIES
            ARCHIVE_OUTPUT_NAME_${configuration} "huxerui_live2d_cubism_framework"
            OUTPUT_NAME_${configuration} "huxerui_live2d_cubism_framework")
endforeach ()

if (APPLE)
    get_target_property(_fw_sources Framework SOURCES)
    list(FILTER _fw_sources EXCLUDE REGEX "CubismShader_Metal\\.mm$")
    set_target_properties(Framework PROPERTIES SOURCES "${_fw_sources}")
    set(_custom_metal_shader "${CMAKE_CURRENT_LIST_DIR}/../src/apple/cubism_shader_metal.mm")
    set_source_files_properties("${_custom_metal_shader}" PROPERTIES COMPILE_OPTIONS "-fno-objc-arc")
    target_sources(Framework PRIVATE "${_custom_metal_shader}")
    target_compile_features(Framework PRIVATE cxx_std_20)
    if (IOS)
        string(TOLOWER "${CMAKE_OSX_SYSROOT}" _live2d_apple_sysroot)
        if (_live2d_apple_sysroot MATCHES "simulator")
            set(PLATFORM_NAME iphonesimulator)
        else ()
            set(PLATFORM_NAME iphoneos)
        endif ()
    else ()
        set(PLATFORM_NAME macosx)
    endif ()
    include(MetalShaders.cmake)
elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(Framework PRIVATE GLEW::GLEW OpenGL::GL)
endif ()

if (FRAMEWORK_SOURCE STREQUAL "OpenGL" OR FRAMEWORK_SOURCE STREQUAL "D3D11")
    include(EmbeddedShaders.cmake)
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/live2d-generated/embedded_shaders.h" DESTINATION include)
endif ()

install(TARGETS Framework ARCHIVE DESTINATION lib)
install(FILES "${_live2d_core_location}"
        DESTINATION lib
        RENAME "${CMAKE_STATIC_LIBRARY_PREFIX}huxerui_live2d_cubism_core${CMAKE_STATIC_LIBRARY_SUFFIX}")
install(FILES "${LIVE2D_CUBISM_NATIVE_ROOT}/Core/include/Live2DCubismCore.h" DESTINATION include)
install(FILES "${LIVE2D_CUBISM_NATIVE_ROOT}/Samples/OpenGL/thirdParty/stb/stb_image.h" DESTINATION include)
install(DIRECTORY "${LIVE2D_CUBISM_NATIVE_ROOT}/Framework/src/" DESTINATION include
        FILES_MATCHING PATTERN "*.hpp" PATTERN "*.h")
