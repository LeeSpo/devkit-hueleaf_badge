cmake_minimum_required(VERSION 3.16)
# v2 builds only the BLE remote layout. Keep the descriptor/project identifier
# stable: installed remote-v1 devices validate it during TF OTA updates.
if(DEFINED HL_REMOTE_BUILD AND NOT HL_REMOTE_BUILD)
    message(FATAL_ERROR "HueLeaf v2 is BLE-only; build traditional v1 from archive/gallery-stock-1.5.0")
endif()
set(SDKCONFIG_DEFAULTS "sdkconfig.defaults;sdkconfig.remote.defaults")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(hueleaf_remote_v1)

# IDF 5.5.4 LP-core support includes UART wake helpers but omits their
# component dependency. Keep the compatibility fix in this project, not SDK.
if(CONFIG_ULP_COPROC_TYPE_LP_CORE)
    idf_component_get_property(hl_ulp_lib ulp COMPONENT_LIB)
    target_link_libraries(${hl_ulp_lib} PRIVATE idf::esp_driver_uart)
endif()

# The remote-v1 layout boots from ota_0. Keep otadata explicit in each flash
# target so the initial boot uses that slot.
partition_table_get_partition_info(HL_FACTORY_OFF "--partition-type app --partition-subtype factory" "offset")
partition_table_get_partition_info(HL_OTA0_OFF "--partition-name ota_0" "offset")
if(NOT HL_OTA0_OFF STREQUAL "0x20000" OR HL_FACTORY_OFF)
    message(FATAL_ERROR "remote-v1 requires partitions.remote.csv")
endif()
set(HL_OTADATA "${CMAKE_BINARY_DIR}/otadata_ota0.bin")
idf_build_get_property(HL_PYTHON PYTHON)
add_custom_command(OUTPUT "${HL_OTADATA}"
    COMMAND ${HL_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/tools/mk_otadata.py" "${HL_OTADATA}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tools/mk_otadata.py" VERBATIM)
add_custom_target(hl_otadata ALL DEPENDS "${HL_OTADATA}")
foreach(tgt flash app-flash otadata-flash)
    if(NOT TARGET ${tgt})
        continue()
    endif()
    add_dependencies(${tgt} hl_otadata)
    foreach(prop FLASH_FILE FLASH_ENTRY IMAGES)
        get_target_property(val ${tgt} ${prop})
        if(NOT val)
            continue()
        endif()
        string(REPLACE "ota_data_initial.bin" "otadata_ota0.bin" val "${val}")
        set_property(TARGET ${tgt} PROPERTY ${prop} "${val}")
    endforeach()
endforeach()
message(STATUS "HueLeaf remote-v1: flash/app-flash -> ota_0 @ ${HL_OTA0_OFF}")
