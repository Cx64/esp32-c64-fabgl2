cmake_minimum_required(VERSION 3.22)

# Support both ../FabGL2-main and the standard component layout ../FabGL2/components/fabgl
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../FabGL2-main/CMakeLists.txt")
    set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../FabGL2-main")
elseif(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../FabGL2-main/components/fabgl/CMakeLists.txt")
    set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../FabGL2-main/components/fabgl")
elseif(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../FabGL2/components/fabgl/CMakeLists.txt")
    set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../FabGL2/components/fabgl")
else()
    set(EXTRA_COMPONENT_DIRS "../FabGL2-main")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
project(esp32-c64-fabgl2)

if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/version.txt")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/version.txt")
endif()
