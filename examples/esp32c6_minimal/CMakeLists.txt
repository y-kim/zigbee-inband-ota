cmake_minimum_required(VERSION 3.16)

# make the zb_inband_ota component (two levels up) visible to this example
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../components")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(zb_inband_ota_c6)
