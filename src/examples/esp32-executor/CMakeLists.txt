cmake_minimum_required(VERSION 3.20)
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../sdk/cpp/ports/esp-idf/nodedeck")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(nodedeck_executor)
