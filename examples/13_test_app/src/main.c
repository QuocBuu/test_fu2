/**
 * @file main.c
 * @brief GSafe G6 test app: web page on the W5500, all module tests in one firmware.
 */
#include "app.h"
#include "hal.h"
#include "net.h"

int main(void) {
    hal_init();
    app_init();
    net_init();
    for (;;) {
        app_poll();
        net_poll();
    }
}
