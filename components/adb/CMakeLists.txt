idf_build_get_property(target IDF_TARGET)

set(srcs adb_key.c adb_net.c adb_conn.c adb_pair.c spake2.c ed25519_min.c)
set(reqs mbedtls esp_timer)

# ADB over USB needs a USB-OTG host controller (ESP32-S2/S3/P4).
if(target STREQUAL "esp32s2" OR target STREQUAL "esp32s3" OR target STREQUAL "esp32p4")
    list(APPEND srcs adb_usb.c)
    list(APPEND reqs usb)
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS include
                       PRIV_INCLUDE_DIRS .
                       REQUIRES ${reqs}
                       PRIV_REQUIRES lwip esp_hw_support)
