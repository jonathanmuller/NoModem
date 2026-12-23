# mhz20: the 20 MHz cell test app (band 7) for the S3, on ESP-IDF v6.1.1. Its own console (main/app_main.c).
cmake_minimum_required(VERSION 3.22)

# Everything is vendored: no component manager, no network at configure time.
set(ENV{IDF_COMPONENT_MANAGER} 0)
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../components")

# The project settings the radio needs, then this app's own. MHZ20_LAB=1 in the environment adds sdkconfig.lab
# (the radio may transmit: the cabled, shielded lab only) and the lab cell (private/lab_cell).
set(SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/../../components/lte_netif/sdkconfig.lte"
                       "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults")
if(DEFINED ENV{MHZ20_LAB})
  set(lab_cell "${CMAKE_CURRENT_LIST_DIR}/../../private/lab_cell/sdkconfig.cell")
  if(NOT EXISTS "${lab_cell}")
    message(FATAL_ERROR "MHZ20_LAB: no lab cell ${lab_cell} (docs/getting-started.md, \"Your cell\")")
  endif()
  list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.lab" "${lab_cell}")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# Only main and what it REQUIRES (plus IDF's common components).
idf_build_set_property(MINIMAL_BUILD ON)
project(mhz20)

# The UE capability names the band of this cell (lte_ue's default is band 1, the 10 MHz cell's).
idf_component_get_property(lte_ue_lib lte_ue COMPONENT_LIB)
target_compile_definitions(${lte_ue_lib} PRIVATE S3_LTE_UE_BAND=1)
