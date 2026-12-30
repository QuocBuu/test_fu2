/**
 * @file main.c
 * @brief Blink every MCU-driven LED in turn (20 blinks in 5 s each), then sound the buzzer for 10 s.
 */
#include "board.h"

#define BLINKS 20U
#define HALF_PERIOD_MS 125U /* 20 x (125 on + 125 off) = 5 s */
#define BUZZER_MS 10000U

typedef struct {
    board_pin_t pin;
    const char *name;
} led_t;

int main(void) {
    const led_t leds[] = {
        {PIN_LED_BAT_OFF, "D7 red    PB0 BAT_OFF"},     {PIN_LED_BAT_ON, "D7 green  PB1 BAT_ON"},
        {PIN_LED_USE_BAT, "D8 red    PB2 USE_BAT"},     {PIN_LED_USE_PWR, "D8 green  PB3 USE_POWER"},
        {PIN_LED_ALM_WAIT, "D9 red    PB4 ALM_WAIT"},   {PIN_LED_ALM_WARN, "D9 green  PB5 ALM_WARNING"},
        {PIN_LED_LTE, "D13 red   PE4 LTE_NETLIGHT"},
    };

    board_init("01_led_buzzer");
    for (uint32_t loop = 1U;; ++loop) {
        printf("--- loop %lu\n", (unsigned long)loop);
        for (uint32_t i = 0U; i < sizeof(leds) / sizeof(leds[0]); ++i) {
            printf("[LED] %s\n", leds[i].name);
            for (uint32_t n = 0U; n < BLINKS; ++n) {
                board_led(leds[i].pin, 1U);
                board_delay_ms(HALF_PERIOD_MS);
                board_led(leds[i].pin, 0U);
                board_delay_ms(HALF_PERIOD_MS);
            }
        }
        printf("[BUZZER] SPK1 PA7 on for 10 s\n");
        board_write(PIN_BUZZER, 1U);
        board_delay_ms(BUZZER_MS);
        board_write(PIN_BUZZER, 0U);
    }
}
