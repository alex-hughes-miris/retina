# hdRetina: Retina as a Hydra render delegate.
#
#   cmake -S hydra -B build -Dpxr_DIR=<OpenUSD install> -DRETINA_DIR=<folder with libretina.so, retina.h and shaders/>
#   cmake --build build && cmake --install build --prefix <where>
#
# c_api/build.sh makes RETINA_DIR (salida/c_api). After installing, point PXR_PLUGINPATH_NAME at
# <where>/plugin/usd.
cmake_minimum_required(VERSION 3.20)
project(hdRetina CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

find_package(pxr REQUIRED)
set(RETINA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../salida/c_api" CACHE PATH "Folder with libretina.so, retina.h and shaders/")
if(NOT EXISTS "${RETINA_DIR}/retina.h")
    message(FATAL_ERROR "No retina.h in ${RETINA_DIR}: run c_api/build.sh or set RETINA_DIR")
endif()

add_library(retina SHARED IMPORTED)
set_target_properties(retina PROPERTIES IMPORTED_LOCATION "${RETINA_DIR}/libretina.so" IMPORTED_NO_SONAME ON)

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
target_compile_options(hdRetina PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-deprecated-declarations -Wno-cpp)
target_link_libraries(hdRetina PRIVATE retina arch tf gf vt plug sdf hd hio)

add_executable(render_usd test/render_usd.cpp)
set_target_properties(render_usd PROPERTIES INSTALL_RPATH "${PXR_CMAKE_DIR}/lib")
target_include_directories(render_usd SYSTEM PRIVATE ${PXR_INCLUDE_DIRS})
target_compile_options(render_usd PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-deprecated-declarations -Wno-cpp)
target_link_libraries(render_usd PRIVATE arch tf gf vt plug sdf usd usdGeom hd cameraUtil usdImaging)

install(TARGETS hdRetina LIBRARY DESTINATION plugin/usd)
install(FILES "${RETINA_DIR}/libretina.so" DESTINATION plugin/usd)
install(FILES hdRetina/plugInfo.json DESTINATION plugin/usd/hdRetina/resources)
install(FILES hdRetina/plugInfo.root.json DESTINATION plugin/usd RENAME plugInfo.json)
install(DIRECTORY "${RETINA_DIR}/shaders" DESTINATION plugin/usd/hdRetina/resources FILES_MATCHING PATTERN "*.spv")
install(TARGETS render_usd RUNTIME DESTINATION bin)
