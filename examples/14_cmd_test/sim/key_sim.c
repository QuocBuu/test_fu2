/**
 * @file key_sim.c
 * @brief board_key() on the PC: keys from stdin. The test bench is the control port of hal_sim.c.
 */
#include <poll.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>
#include "hal.h"

uint32_t board_key(void) {
    struct pollfd input = {0, POLLIN, 0};
    unsigned char key = 0;
    uint32_t version = 0;
    hal_w5500(0x39, 0, &version, 1); /* the simulator serves its control port here */
    if (poll(&input, 1, 0) <= 0) { return 0; }
    if (read(0, &key, 1) != 1) { exit(0); }
    return key;
}
