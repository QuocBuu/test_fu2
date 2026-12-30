/**
 * @file main.c
 * @brief Scan the four isolated inputs.
 */
#include "board.h"

static const char *state_name(uint32_t bits) {
    switch (bits) {
        case 0U: return "open";
        case 2U: return "EOL";
        case 3U: return "GND";
        default: return "fault";
    }
}

int main(void) {
    board_init("04_inputs");
    board_output(PIN_IN_SEL_A, 1U);
    board_output(PIN_IN_SEL_B, 1U);
    uint32_t previous[4] = {4U, 4U, 4U, 4U};
    printf("PF2/PF3: 0/0=open, 1/0=EOL, 1/1=GND_ISO, 0/1=fault\n");
    for (;;) {
        uint32_t start = SysTick->VAL, values[4], changed = 0U, all_ground = 1U;
        for (uint32_t i = 0U; i < 4U; ++i) {
            board_write(PIN_IN_SEL_A, (i & 1U) == 0U);
            board_write(PIN_IN_SEL_B, (i & 2U) == 0U);
            board_delay_ms(5U);
            values[i] = (board_read_pf(2U) << 1) | board_read_pf(3U);
            changed |= values[i] != previous[i];
            all_ground &= values[i] == 3U;
            previous[i] = values[i];
        }
        if (changed != 0U) {
            for (uint32_t i = 0U; i < 4U; ++i) {
                printf("IN%lu=%lu/%lu(%s)%c", (unsigned long)(i + 1U),
                       (unsigned long)(values[i] >> 1), (unsigned long)(values[i] & 1U),
                       state_name(values[i]), i == 3U ? '\n' : ' ');
            }
            if (all_ground != 0U) { printf("Hint: +3V3_ISO may be missing (all four = 1/1).\n"); }
        }
        uint32_t last = SysTick->VAL;
        uint32_t elapsed = (start - last) & 0x00FFFFFFU;
        while (elapsed < SystemCoreClock / 10U) {
            uint32_t now = SysTick->VAL;
            elapsed += (last - now) & 0x00FFFFFFU;
            last = now;
        }
    }
}
