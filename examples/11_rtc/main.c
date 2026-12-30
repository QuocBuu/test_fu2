/**
 * @file main.c
 * @brief Compare ten RTC seconds with the SysTick timebase.
 */
#include "board.h"
#include "crm/neon_crm.h"
#include "rtc/neon_rtc.h"

static uint32_t last_tick, remainder, elapsed_ms;

static uint32_t milliseconds(void) {
    uint32_t now = SysTick->VAL;
    remainder += (last_tick - now) & 0x00FFFFFFU;
    last_tick = now;
    uint32_t ticks_per_ms = SystemCoreClock / 1000U;
    elapsed_ms += remainder / ticks_per_ms;
    remainder %= ticks_per_ms;
    return elapsed_ms;
}

static uint32_t seconds_of_day(const neon_rtc_time_t *time) {
    return time->hour * 3600U + time->minute * 60U + time->second;
}

static uint32_t next_second(uint32_t previous, neon_rtc_time_t *time) {
    uint32_t start = milliseconds();
    while (milliseconds() - start < 3000U) {
        if (neon_rtc_get_time(RTC, time) != NEON_OK) { return 0U; }
        if (seconds_of_day(time) != previous) { return 1U; }
    }
    return 0U;
}

static void timing_test(void) {
    neon_rtc_time_t time = {0U};
    if (neon_rtc_get_time(RTC, &time) != NEON_OK || next_second(seconds_of_day(&time), &time) == 0U) {
        board_check(0U, "RTC seconds never changed; check X1 32.768 kHz crystal");
        return;
    }
    /* Start on a second edge to exclude the initial fractional second. */
    uint32_t start = milliseconds(), previous = seconds_of_day(&time), ok = 1U;
    for (uint32_t i = 0U; i < 10U; ++i) {
        if (next_second(previous, &time) == 0U) { ok = 0U; break; }
        uint32_t now = seconds_of_day(&time);
        if (now != (previous + 1U) % 86400U) { ok = 0U; break; }
        previous = now;
    }
    uint32_t measured = milliseconds() - start;
    printf("[RTC] 10 RTC seconds measured by SysTick: %lu ms\n", (unsigned long)measured);
    board_check(ok != 0U && measured >= 9800U && measured <= 10200U, "RTC within 2 percent of 10000 ms");
    if (ok == 0U) { printf("Hint: check X1 and the RTC clock if seconds stop or skip.\n"); }
}

static uint32_t set_calendar(void) {
    const neon_rtc_date_t date = {.year = 2026U, .month = 1U, .date = 1U, .day = 0U};
    const neon_rtc_time_t time = {.hour = 0U, .minute = 0U, .second = 0U};
    if (neon_rtc_set_date(RTC, &date) != NEON_OK || neon_rtc_set_time(RTC, &time) != NEON_OK) { return 0U; }
    uint32_t start = milliseconds();
    while (milliseconds() - start < 2000U) {
        neon_rtc_date_t actual_date = {0U};
        neon_rtc_time_t actual_time = {0U};
        if (neon_rtc_get_date(RTC, &actual_date) != NEON_OK || neon_rtc_get_time(RTC, &actual_time) != NEON_OK) {
            return 0U;
        }
        if (actual_date.year == 2026U && actual_date.month == 1U && actual_date.date == 1U &&
            seconds_of_day(&actual_time) == 0U) { return 1U; }
    }
    return 0U;
}

int main(void) {
    board_init("11_rtc");
    last_tick = SysTick->VAL;
    neon_rtc_config_t config = {.clock_frequency_hz = 0U, .prescaler = 327U};
    if (!board_check(neon_crm_peripheral_clock_enable(NEON_CRM_PERIPHERAL_RTC) == NEON_OK &&
                     neon_crm_peripheral_reset(NEON_CRM_PERIPHERAL_RTC) == NEON_OK &&
                     neon_rtc_init(RTC, &config) == NEON_OK, "RTC CRM clock/reset, prescaler 327")) { return 0; }
    if (board_check(set_calendar(), "RTC set 2026-01-01 00:00:00") != 0U) { timing_test(); }
    else { printf("Hint: check X1 if RTC does not latch or advance.\n"); }
    uint32_t last_print = milliseconds();
    for (;;) {
        if (milliseconds() - last_print >= 1000U) {
            last_print = milliseconds();
            neon_rtc_date_t date = {0U};
            neon_rtc_time_t time = {0U}, after = {0U};
            uint32_t ok = neon_rtc_get_time(RTC, &time) == NEON_OK &&
                          neon_rtc_get_date(RTC, &date) == NEON_OK &&
                          neon_rtc_get_time(RTC, &after) == NEON_OK;
            if (ok != 0U && seconds_of_day(&time) == seconds_of_day(&after)) {
                printf("[RTC] %04lu-%02lu-%02lu %02lu:%02lu:%02lu\n", (unsigned long)date.year,
                       (unsigned long)date.month, (unsigned long)date.date, (unsigned long)time.hour,
                       (unsigned long)time.minute, (unsigned long)time.second);
            } else { board_check(0U, "RTC time read unstable or failed"); }
        }
        board_delay_ms(1U);
    }
}
