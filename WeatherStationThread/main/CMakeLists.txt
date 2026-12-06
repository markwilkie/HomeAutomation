idf_component_register(SRCS "main.c" "status_led.c" "bench_test.c" "thread_net.c" "reach_test.c"
                            "bme280.c" "sensors.c" "pulses.c" "charge.c" "ota.c" "mqtt_report.c" "settings.c" "station.c"
                       INCLUDE_DIRS "." "../include"
                       REQUIRES esp_driver_gpio esp_app_format esp_system esp_hw_support esp_timer
                                esp_adc esp_driver_i2c esp_driver_uart esp_driver_usb_serial_jtag
                                openthread esp_netif esp_event nvs_flash vfs lwip json app_update mbedtls mqtt tcp_transport)
