idf_component_register(SRCS "main.c" "net.c" "board.c" "store.c" "periph.c" "dma.c" "chip.c" "sock.c" "ble.c" "peer.c" "httpc.c" "https.c" "save.c"
                       INCLUDE_DIRS "."
                       REQUIRES sal agent esp_wifi esp_netif esp_event nvs_flash esp-tls mbedtls wpa_supplicant
                                esp_timer driver esp_driver_usb_serial_jtag esp_driver_gpio esp_driver_i2c
                                esp_driver_ledc esp_driver_rmt esp_adc spiffs lwip bt esp_mm esp_partition)
