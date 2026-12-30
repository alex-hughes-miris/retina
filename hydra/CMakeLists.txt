# hdRetina: Retina as a Hydra render delegate.
#
#   cmake -S hydra -B build -Dpxr_DIR=<OpenUSD install> -DRETINA_DIR=<folder with the engine library, retina.h and shaders/>
#   cmake --build build && cmake --install build --prefix <where>
#
# c_api/build.sh makes RETINA_DIR on Linux (salida/c_api) and c_api/build.ps1 on Windows (salida/c_api_win).
# After installing, point PXR_PLUGINPATH_NAME at <where>/plugin/usd. On Windows the OpenUSD bin and lib
# folders must also be on PATH; retina.dll is installed beside the plugin.
cmake_minimum_required(VERSION 3.20)
project(hdRetina CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

find_package(pxr REQUIRED)
if(WIN32)
    set(RETINA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../salida/c_api_win" CACHE PATH "Folder with retina.dll, retina.lib, retina.h and shaders/")
    set(RETINA_LIBRARY "${RETINA_DIR}/retina.dll")
else()
    set(RETINA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../salida/c_api" CACHE PATH "Folder with libretina.so, retina.h and shaders/")
    set(RETINA_LIBRARY "${RETINA_DIR}/libretina.so")
endif()
if(NOT EXISTS "${RETINA_DIR}/retina.h")
    message(FATAL_ERROR "No retina.h in ${RETINA_DIR}: run c_api/build.sh (c_api/build.ps1 on Windows) or set RETINA_DIR")
endif()

add_library(retina SHARED IMPORTED)
if(WIN32)
    set_target_properties(retina PROPERTIES IMPORTED_LOCATION "${RETINA_LIBRARY}" IMPORTED_IMPLIB "${RETINA_DIR}/retina.lib")
else()
    set_target_properties(retina PROPERTIES IMPORTED_LOCATION "${RETINA_LIBRARY}" IMPORTED_NO_SONAME ON)
endif()

if(MSVC)
    set(HDRETINA_WARNINGS /W3 /wd4244 /wd4267 /wd4305 /wd4996)
    add_compile_definitions(NOMINMAX _USE_MATH_DEFINES)
else()
    set(HDRETINA_WARNINGS -Wall -Wextra -Wno-unused-parameter -Wno-deprecated-declarations -Wno-cpp)
endif()

add_library(hdRetina SHARED
    hdRetina/light.cpp
    hdRetina/material.cpp
    hdRetina/mesh.cpp
    hdRetina/renderBuffer.cpp
    hdRetina/renderDelegate.cpp
    hdRetina/renderPass.cpp
    hdRetina/rendererPlugin.cpp
)
set_target_properties(hdRetina PROPERTIES PREFIX "" INSTALL_RPATH "$ORIGIN;${PXR_CMAKE_DIR}/lib" BUILD_RPATH "${RETINA_DIR}")
target_include_directories(hdRetina PRIVATE "${RETINA_DIR}")
target_include_directories(hdRetina SYSTEM PRIVATE ${PXR_INCLUDE_DIRS})
target_compile_definitions(hdRetina PRIVATE MFB_PACKAGE_NAME=hdRetina MFB_ALT_PACKAGE_NAME=hdRetina)
target_compile_options(hdRetina PRIVATE ${HDRETINA_WARNINGS})
target_link_libraries(hdRetina PRIVATE retina arch tf gf js vt plug ar sdf hd hio)
# MaterialX networks need an OpenUSD built with MaterialX; without one the delegate understands UsdPreviewSurface only.
if(TARGET hdMtlx)
    target_compile_definitions(hdRetina PRIVATE HDRETINA_MATERIALX)
    target_sources(hdRetina PRIVATE hdRetina/materialx.cpp hdRetina/mtlxGenerator.cpp)
    target_link_libraries(hdRetina PRIVATE hdMtlx MaterialXCore MaterialXFormat MaterialXGenShader MaterialXGenGlsl)
    # The tracers are compiled again around the generated code, from their sources.
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/" DESTINATION plugin/usd/hdRetina/resources/glsl FILES_MATCHING PATTERN "*.glsl" PATTERN "*.comp")
    # The generator on its own, for the checks in materialx/ and for hosts of the C API.
    add_executable(gen_retina materialx/gen_retina.cpp hdRetina/mtlxGenerator.cpp)
    target_compile_options(gen_retina PRIVATE ${HDRETINA_WARNINGS})
    target_link_libraries(gen_retina PRIVATE MaterialXCore MaterialXFormat MaterialXGenShader MaterialXGenGlsl)
    install(TARGETS gen_retina RUNTIME DESTINATION bin)
endif()

add_executable(render_usd test/render_usd.cpp)
set_target_properties(render_usd PROPERTIES INSTALL_RPATH "${PXR_CMAKE_DIR}/lib")
target_include_directories(render_usd SYSTEM PRIVATE ${PXR_INCLUDE_DIRS})
target_compile_options(render_usd PRIVATE ${HDRETINA_WARNINGS})
target_link_libraries(render_usd PRIVATE arch tf gf vt plug sdf usd usdGeom hd cameraUtil usdImaging)

# plugInfo.json names the library file, which is hdRetina.so or hdRetina.dll.
set(HDRETINA_LIBRARY_FILE "hdRetina${CMAKE_SHARED_LIBRARY_SUFFIX}")
configure_file(hdRetina/plugInfo.json "${CMAKE_CURRENT_BINARY_DIR}/plugInfo.json" @ONLY)
install(TARGETS hdRetina LIBRARY DESTINATION plugin/usd RUNTIME DESTINATION plugin/usd)
install(FILES "${RETINA_LIBRARY}" DESTINATION plugin/usd)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/plugInfo.json" DESTINATION plugin/usd/hdRetina/resources)
install(FILES hdRetina/plugInfo.root.json DESTINATION plugin/usd RENAME plugInfo.json)
install(DIRECTORY "${RETINA_DIR}/shaders" DESTINATION plugin/usd/hdRetina/resources FILES_MATCHING PATTERN "*.spv")
install(TARGETS render_usd RUNTIME DESTINATION bin)
