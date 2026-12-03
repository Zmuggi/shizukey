#include <stdio.h>
#include "esp_event.h"
#include "esp_netif.h"
#include "nvs_flash.h"
#include "protocol_examples_common.h"

#define TEST_HOST "10.0.2.2" /* QEMU user networking: the host's loopback */
#define main client_main
#include "../../test_client.c"
#undef main

void app_main(void) {
    nvs_flash_init();
    esp_netif_init();
    esp_event_loop_create_default();
    ESP_ERROR_CHECK(example_connect());
    char port[8];
    snprintf(port, sizeof(port), "%d", CONFIG_TEST_PORT);
    char *argv[] = {"test", port, NULL};
    int rc = client_main(2, argv);
    printf("\nQEMU_TEST_RESULT=%s\n", rc == 0 ? "PASS" : "FAIL");
    fflush(stdout);
}
