# Junction board project: the traffic light controller.
cmake_minimum_required(VERSION 3.16)

# Pull in the shared `common` component that lives beside this project.
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../common")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(junction)
