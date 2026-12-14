cmake_minimum_required(VERSION 3.16)

# version.txt is the firmware version; see tools/ESP_BUILDS.md.
include(${CMAKE_CURRENT_LIST_DIR}/../tools/cmake/idf_project_defaults.cmake)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(weatherstation-thread)

# Periodic parent search (0.9.3, Mark 2026-12-14): OpenThread only picks a
# parent when it attaches, so after the border router's outage on
# 2026-12-12 the station stayed on a -86 dBm parent (the Spa Monitor) for
# days. With this, every ~9 min it checks the parent's average RSS and, if
# worse than -70 dBm, looks for a better parent (then at most once per 10 h,
# OpenThread's backoff). Off by default in ESP-IDF 5.4.1.
idf_component_get_property(ot_lib openthread COMPONENT_LIB)
target_compile_definitions(${ot_lib} PRIVATE
    OPENTHREAD_CONFIG_PARENT_SEARCH_ENABLE=1
    OPENTHREAD_CONFIG_PARENT_SEARCH_RSS_THRESHOLD=-70)
