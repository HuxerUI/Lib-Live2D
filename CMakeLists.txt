cmake_minimum_required(VERSION 3.20)

# CMake initializes Apple deployment defaults during the first project() call.
# Explicit settings and toolchains retain ownership of their target platform.
if (CMAKE_HOST_APPLE AND (NOT CMAKE_SYSTEM_NAME OR CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        AND NOT CMAKE_TOOLCHAIN_FILE AND "$ENV{CMAKE_TOOLCHAIN_FILE}" STREQUAL ""
        AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET AND "$ENV{MACOSX_DEPLOYMENT_TARGET}" STREQUAL "")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "Minimum macOS deployment target")
endif ()

project(huxerui_live2d VERSION 0.2.0 LANGUAGES NONE)

option(LIVE2D_ALLOW_MISSING_SDK "Build stub returning UnsupportedBackend when Cubism SDK is missing" OFF)
option(LIVE2D_BUILD_GPU_BACKENDS "Build built-in platform GPU surfaces" ON)
option(LIVE2D_LINUX_HEADLESS_EGL "Enable displayless EGL surfaceless backend for PixelsOnly on Linux" ON)

include("${CMAKE_CURRENT_SOURCE_DIR}/HuxerUIProject.cmake")

if (NOT HUXERUI_LIBRARY_GRAPH_ONLY)
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/CubismProbe.cmake")
endif ()

set(LIBRARY_SOURCE_FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/src/model.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/model_view.cpp"
)

if (NOT HUXERUI_LIBRARY_GRAPH_ONLY)
    if (LIVE2D_CUBISM_AVAILABLE)
        if (EMSCRIPTEN)
            file(GLOB_RECURSE LIBRARY_WEB_SOURCE_FILES CONFIGURE_DEPENDS
                    "${CMAKE_CURRENT_SOURCE_DIR}/platform/web/src/*.cpp"
            )
            list(APPEND LIBRARY_SOURCE_FILES ${LIBRARY_WEB_SOURCE_FILES})
        else ()
            list(APPEND LIBRARY_SOURCE_FILES
                    "${CMAKE_CURRENT_SOURCE_DIR}/src/native/image_decode.cpp"
                    "${CMAKE_CURRENT_SOURCE_DIR}/src/native/native_asset.cpp"
                    "${CMAKE_CURRENT_SOURCE_DIR}/src/native/native_model.cpp"
            )
            if (LIVE2D_BUILD_GPU_BACKENDS)
                if (ANDROID)
                    file(GLOB_RECURSE LIBRARY_ANDROID_SOURCE_FILES CONFIGURE_DEPENDS
                            "${CMAKE_CURRENT_SOURCE_DIR}/platform/android/src/main/cpp/*.cpp")
                    list(APPEND LIBRARY_SOURCE_FILES ${LIBRARY_ANDROID_SOURCE_FILES})
                elseif (WIN32)
                    file(GLOB_RECURSE LIBRARY_WINDOWS_SOURCE_FILES CONFIGURE_DEPENDS
                            "${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/src/*.cpp")
                    list(APPEND LIBRARY_SOURCE_FILES ${LIBRARY_WINDOWS_SOURCE_FILES})
                elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux")
                    file(GLOB_RECURSE LIBRARY_LINUX_SOURCE_FILES CONFIGURE_DEPENDS
                            "${CMAKE_CURRENT_SOURCE_DIR}/platform/linux/src/*.cpp")
                    list(APPEND LIBRARY_SOURCE_FILES ${LIBRARY_LINUX_SOURCE_FILES})
                elseif (IOS)
                    file(GLOB_RECURSE LIBRARY_IOS_SOURCE_FILES CONFIGURE_DEPENDS
                            "${CMAKE_CURRENT_SOURCE_DIR}/platform/ios/src/*.mm")
                    list(APPEND LIBRARY_SOURCE_FILES ${LIBRARY_IOS_SOURCE_FILES})
                elseif (APPLE)
                    file(GLOB_RECURSE LIBRARY_MACOS_SOURCE_FILES CONFIGURE_DEPENDS
                            "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/src/*.mm")
                    list(APPEND LIBRARY_SOURCE_FILES ${LIBRARY_MACOS_SOURCE_FILES})
                endif ()
            endif ()
        endif ()
    endif ()
endif ()

huxerui_add_library(huxerui_live2d
        SOURCES
            ${LIBRARY_SOURCE_FILES}
        PUBLIC_INCLUDES
            "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
            "$<INSTALL_INTERFACE:include>"
)

add_library(HuxerUI::Live2D ALIAS huxerui_live2d)

huxerui_add_resources(huxerui_live2d
        ROOT resources
        NAMESPACE huxerui_live2d
)

if (HUXERUI_LIBRARY_GRAPH_ONLY)
    return()
endif ()

target_include_directories(huxerui_live2d PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_features(huxerui_live2d PUBLIC cxx_std_20)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/Cubism.cmake")
if (NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    set(LIVE2D_CUBISM_AVAILABLE "${LIVE2D_CUBISM_AVAILABLE}" PARENT_SCOPE)
    set(LIVE2D_CUBISM_REASON "${LIVE2D_CUBISM_REASON}" PARENT_SCOPE)
endif ()
