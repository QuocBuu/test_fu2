/**
 * @file board.c
 * @brief GSafe G6 Rev1.2 helpers shared by the examples.
 */
#include "board.h"
#include "console/neon_console.h"
#include "uart/neon_uart.h"

#define TICK_MASK 0x00FFFFFFUL /* SysTick is a 24-bit down counter */
#define PAD_CTRL_COUNT 5U

/* First pad-control register of the die side that carries the pin. */
static volatile uint32_t *pad_ctrl(board_pin_t pin) {
    if (pin.port == GPIOA) {
        return &SYSCSR->LEFT_PAD_CTRL0;
    }
    if (pin.port == GPIOB) {
        return pin.pin < 6U ? &SYSCSR->BOT_PAD_CTRL0 : &SYSCSR->RIGHT_PAD_CTRL0;
    }
    if (pin.port == GPIOC) {
        return pin.pin < 5U ? &SYSCSR->RIGHT_PAD_CTRL0 : &SYSCSR->TOP_PAD_CTRL0;
    }
    if (pin.port == GPIOE && pin.pin == 4U) {
        return &SYSCSR->BOT_PAD_CTRL0;
    }
    return &SYSCSR->TOP_PAD_CTRL0;
}

/* PAD_CTRL0..4 only describe pads 0..11 of a side. For pads 12 and up (PA2..PA7, PC2..PC4,
 * PD5..PD7, PE0..PE2) the SDK shifts past that field and changes the settings of other pads. */
static uint32_t has_pad_ctrl(board_pin_t pin) {
    if (pin.port == GPIOA) {
        return pin.pin < 2U;
    }
    if (pin.port == GPIOC) {
        return pin.pin < 2U || pin.pin > 4U;
    }
    if (pin.port == GPIOD) {
        return pin.pin < 5U;
    }
    return pin.port == GPIOB || pin.pin == 4U;
}

static void configure(board_pin_t pin, neon_gpio_mode_t mode, uint32_t level) {
    neon_gpio_config_t config;
    neon_gpio_get_default_config(&config);
    config.pin = 1UL << pin.pin;
    config.mode = mode;
    config.pull = NEON_GPIO_PULL_NONE;
    config.initial_state = level != 0U ? NEON_GPIO_PIN_SET : NEON_GPIO_PIN_RESET;

    volatile uint32_t *ctrl = pad_ctrl(pin);
    uint32_t saved[PAD_CTRL_COUNT];
    for (uint32_t i = 0U; i < PAD_CTRL_COUNT; ++i) {
        saved[i] = ctrl[i];
    }
    (void)neon_gpio_clock_enable(pin.port);
    neon_status_t status = neon_gpio_init(pin.port, &config);
    if (has_pad_ctrl(pin) == 0U) {
        for (uint32_t i = 0U; i < PAD_CTRL_COUNT; ++i) {
            ctrl[i] = saved[i];
        }
    }
    if (status != NEON_OK) {
        printf("[FAIL] GPIO init pin %lu status=%lu\n", (unsigned long)pin.pin, (unsigned long)status);
    }
}

void board_output(board_pin_t pin, uint32_t level) {
    configure(pin, NEON_GPIO_MODE_OUTPUT, level);
}

void board_input(board_pin_t pin) {
    configure(pin, NEON_GPIO_MODE_INPUT, 0U);
}

void board_write(board_pin_t pin, uint32_t level) {
    neon_gpio_write_pin(pin.port, 1UL << pin.pin, level != 0U ? 1U : 0U);
}

uint32_t board_read(board_pin_t pin) {
    return neon_gpio_read_pin(pin.port, 1UL << pin.pin);
}

uint32_t board_read_pf(uint32_t pin) {
    return (GPIOF->IN >> pin) & 1UL;
}

void board_led(board_pin_t led, uint32_t on) {
    board_write(led, on == 0U);
}

/* Accumulate SysTick differences, so slow XIP fetches do not stretch the delay. */
static void delay_ticks(uint32_t ticks) {
    uint32_t last = SysTick->VAL;
    uint32_t elapsed = 0U;
    while (elapsed < ticks) {
        uint32_t now = SysTick->VAL;
        elapsed += (last - now) & TICK_MASK;
        last = now;
    }
}

void board_delay_us(uint32_t us) {
    delay_ticks((SystemCoreClock / 1000000UL) * us);
}

void board_delay_ms(uint32_t ms) {
    while (ms > 1000UL) {
        delay_ticks(SystemCoreClock);
        ms -= 1000UL;
    }
    delay_ticks((SystemCoreClock / 1000UL) * ms);
}

uint32_t board_key(void) {
    uint32_t key = 0U;
    neon_uart_handle_t *uart = neon_console_get_uart();
    if (uart == NULL) {
        return 0U;
    }
    neon_status_t status = neon_uart_try_receive(uart, &key);
    if (status != NEON_OK) {
        if (status != NEON_TIMEOUT) {
            neon_uart_clear_error(uart); /* a key during a long printf can overrun the receiver */
        }
        return 0U;
    }
    return key & 0xFFU;
}

uint32_t board_check(uint32_t ok, const char *what) {
    printf("%s %s\n", ok != 0U ? "[PASS]" : "[FAIL]", what);
    return ok;
}

void board_init(const char *name) {
    SysTick->LOAD = TICK_MASK;
    SysTick->VAL = 0U;
    SysTick->CTRL = SysTick_CTRL_CLKSOURCE_Msk | SysTick_CTRL_ENABLE_Msk;

    board_output(PIN_LED_BAT_OFF, 1U);
    board_output(PIN_LED_BAT_ON, 1U);
    board_output(PIN_LED_USE_BAT, 1U);
    board_output(PIN_LED_USE_PWR, 1U);
    board_output(PIN_LED_ALM_WAIT, 1U);
    board_output(PIN_LED_ALM_WARN, 1U);
    board_output(PIN_LED_LTE, 1U);
    board_output(PIN_BUZZER, 0U);
    board_output(PIN_LTE_RST, 0U);
    board_output(PIN_LTE_PWRKEY, 0U);
    board_output(PIN_LTE_PTRG, 0U);

    printf("\n=== GSafe G6 Rev1.2 | %s | %s | %lu Hz ===\n", name,
           GSAFE_XIP ? "XIP (boot 111)" : "iFlash (boot 000/100)", (unsigned long)SystemCoreClock);
}
