idf_component_register(SRCS "main.c" "epd_ssd1677.c" "cizim.c" "kart.c" "kurulum.c" "ag.c" "panel.c" "pmic.c" "iz.c" "takan.c" "imu.c"
                            "yazi/nar_medium.c" "yazi/nar_semibold.c"
                       INCLUDE_DIRS "."
                       EMBED_TXTFILES "sayfa.html"
                       REQUIRES driver esp_driver_i2c esp_driver_spi esp_driver_gpio console esp_timer esp_driver_usb_serial_jtag esp_wifi esp_netif
                                esp_event esp_http_server esp_http_client nvs_flash mbedtls json esp_partition lwip bt esp_rom)
