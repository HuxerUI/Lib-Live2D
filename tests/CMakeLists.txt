cmake_minimum_required(VERSION 3.20)

if (CMAKE_HOST_APPLE AND (NOT CMAKE_SYSTEM_NAME OR CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        AND NOT CMAKE_TOOLCHAIN_FILE AND "$ENV{CMAKE_TOOLCHAIN_FILE}" STREQUAL ""
        AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET AND "$ENV{MACOSX_DEPLOYMENT_TARGET}" STREQUAL "")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "Minimum macOS deployment target")
endif ()

project(live2d_tests LANGUAGES CXX)

find_package(HuxerUI CONFIG REQUIRED COMPONENTS static testing)

add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_BINARY_DIR}/live2d")

enable_testing()

if (APPLE AND NOT IOS)
    add_executable(live2d_host_contract host_contract.cpp)
    target_compile_features(live2d_host_contract PRIVATE cxx_std_20)
    target_link_libraries(live2d_host_contract PRIVATE HuxerUI::testing)
    huxerui_enable_codegen(live2d_host_contract)
    add_test(NAME live2d_host_contract COMMAND live2d_host_contract)
endif ()

if (LIVE2D_CUBISM_AVAILABLE)
    set(LIVE2D_TEST_WANKO "${LIVE2D_CUBISM_NATIVE_ROOT}/Samples/Resources/Wanko")
    set(LIVE2D_TEST_MAO "${CMAKE_CURRENT_SOURCE_DIR}/../examples/preview/resources/raw/Mao")

    # Plain CLI executable (intentionally NOT a MACOSX_BUNDLE) verifying embedded Metal shader & headless API.
    add_executable(live2d_headless_session headless_session.cpp)
    target_compile_features(live2d_headless_session PRIVATE cxx_std_20)
    target_link_libraries(live2d_headless_session PRIVATE HuxerUI::Live2D HuxerUI::huxerui_static)
    target_compile_definitions(live2d_headless_session PRIVATE
            LIVE2D_TEST_MODEL_ROOT="${LIVE2D_TEST_WANKO}"
            LIVE2D_TEST_MAO_ROOT="${LIVE2D_TEST_MAO}"
            LIVE2D_HAS_GPU_BACKEND=$<IF:$<BOOL:${LIVE2D_BUILD_GPU_BACKENDS}>,1,0>)
    add_test(NAME live2d_headless_session COMMAND live2d_headless_session)

    if (LIVE2D_BUILD_GPU_BACKENDS AND APPLE AND NOT IOS)
        # Plain CLI executable (no .app bundle!) running full HuxerUI UiTest + Metal rendering.
        add_executable(live2d_model_integration model_integration.cpp)
        target_compile_features(live2d_model_integration PRIVATE cxx_std_20)
        target_link_libraries(live2d_model_integration PRIVATE HuxerUI::Live2D HuxerUI::testing)
        target_compile_definitions(live2d_model_integration PRIVATE
                LIVE2D_TEST_MODEL_ROOT="${LIVE2D_TEST_WANKO}"
                LIVE2D_TEST_MAO_ROOT="${LIVE2D_TEST_MAO}")
        huxerui_enable_codegen(live2d_model_integration)
        add_test(NAME live2d_model_integration COMMAND live2d_model_integration)
    endif ()
else ()
    add_executable(live2d_stub_backend stub_backend_test.cpp)
    target_compile_features(live2d_stub_backend PRIVATE cxx_std_20)
    target_link_libraries(live2d_stub_backend PRIVATE HuxerUI::Live2D HuxerUI::huxerui_static)
    add_test(NAME live2d_stub_backend COMMAND live2d_stub_backend)
endif ()
