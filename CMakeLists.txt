cmake_minimum_required(VERSION 3.16)

# components/zb_inband_ota is auto-discovered (it lives in this project's components/).
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(zb_inband_ota_c6)

# Optional: pre-bake the firmware image. Drop a vendor .ota at firmware/image.ota
# and `idf.py flash` writes it into the "otaimg" partition together with the app,
# so no separate parttool step is needed. (No image committed here — see
# firmware/README.md. Without the file the build still works; flash the image
# yourself later.)
set(ZBOTA_IMAGE "${CMAKE_CURRENT_LIST_DIR}/firmware/image.ota")
if(EXISTS "${ZBOTA_IMAGE}")
    message(STATUS "zb_inband_ota: pre-baking ${ZBOTA_IMAGE} into 'otaimg'")
    esptool_py_flash_to_partition(flash "otaimg" "${ZBOTA_IMAGE}")
endif()
