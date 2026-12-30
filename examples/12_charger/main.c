/**
 * @file main.c
 * @brief Charger status and active-low charge enable.
 */
#include "board.h"

static uint32_t previous = 4U;

static void observe(uint32_t duration_ms) {
    for (uint32_t ms = 0U; ms < duration_ms; ms += 10U) {
        uint32_t stat = board_read(PIN_CHG_STAT), pg = board_read(PIN_CHG_PG);
        uint32_t state = (stat << 1) | pg;
        if (state != previous) {
            printf("[CHARGER] CHG_STAT=%lu (%s), CHG_PG=%lu (%s)\n",
                   (unsigned long)stat, stat == 0U ? "charging" : "not charging",
                   (unsigned long)pg, pg == 0U ? "+5V input good" : "+5V input not good");
            previous = state;
        }
        board_delay_ms(10U);
    }
}

int main(void) {
    board_init("12_charger");
    board_output(PIN_CHG_CE, 0U);
    board_input(PIN_CHG_STAT);
    board_input(PIN_CHG_PG);
    printf("Connect 24 V and battery; observe status and D4.\n");
    for (;;) {
        board_write(PIN_CHG_CE, 0U);
        printf("[CHARGER] CHG_CE=0: charging enabled for 10 s\n");
        observe(10000U);
        board_write(PIN_CHG_CE, 1U);
        printf("[CHARGER] CHG_CE=1: charging disabled for 5 s\n");
        observe(5000U);
    }
}
