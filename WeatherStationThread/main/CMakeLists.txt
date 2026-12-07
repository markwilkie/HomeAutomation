idf_component_register(SRCS "main.c" "status_led.c" "bench_test.c" "thread_net.c" "reach_test.c"
                            "bme280.c" "sensors.c" "pulses.c" "charge.c" "ota.c" "mqtt_report.c" "settings.c" "station.c" "logbuf.c"
                       INCLUDE_DIRS "." "../include"
                       REQUIRES esp_driver_gpio esp_app_format esp_system esp_hw_support esp_timer
                                esp_adc esp_driver_i2c esp_driver_uart esp_driver_usb_serial_jtag
                                openthread esp_netif esp_event nvs_flash vfs lwip json app_update mbedtls mqtt tcp_transport ulp)

# LP-core pulse counter (PLAN.md M3): main/ulp/main.c runs on the LP core;
# pulses.c includes the generated ulp_main.h.
ulp_embed_binary(ulp_main "ulp/main.c" "pulses.c")

# OTA rollback test hook (main/mqtt_report.c): a build with the untracked
# main/ota_test_break.h never delivers reports.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/ota_test_break.h")
    message(WARNING "ota_test_break.h present: OTA ROLLBACK TEST BUILD, never deploy")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE OTA_TEST_BREAK=1)
endif()
