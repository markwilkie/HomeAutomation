idf_component_register(SRCS "main.c" "status_led.c" "bench_test.c"
                       INCLUDE_DIRS "." "../include"
                       REQUIRES esp_driver_gpio esp_app_format esp_system esp_hw_support esp_timer
                                esp_adc esp_driver_i2c esp_driver_uart esp_driver_usb_serial_jtag)
