#pragma once

#include <stdbool.h>

/*
 * Board-specific setup that has to happen before the USB host is started.
 *
 * Espressif ESP32-S3-USB-OTG: the USB-A host port is behind a USB switch and a
 * power path that the firmware has to enable (USB_SEL, DEV_VBUS_EN / BOOST_EN,
 * LIMIT_EN). On all other boards this does nothing.
 */
void board_usb_host_power(bool on);
