/**
 * @file main.c
 * @brief Supply status and battery voltage.
 */
#include "board.h"
#include "adc/neon_adc.h"
#include "crm/neon_crm.h"

#define VREFP_MV 3300U /* Measure VREFP, set by VR1. */

static uint32_t average(uint32_t channel, uint32_t *result) {
    neon_adc_config_t config;
    uint32_t samples[8] = {0U}, sum = 0U;
    neon_adc_get_default_config(&config);
    config.channel = channel;
    config.sample_count = 16U;
    neon_status_t status = neon_adc_init(ADC, &config);
    if (status == NEON_OK) { status = neon_adc_start_conversion(ADC); }
    if (status == NEON_OK) {
        status = neon_adc_read_samples(ADC, (uint16_t *)samples, 16U, 1000000U);
    }
    (void)neon_adc_deinit(ADC);
    if (status != NEON_OK) { return 0U; }
    for (uint32_t i = 0U; i < 16U; ++i) {
        uint32_t value = (samples[i / 2U] >> (16U * (i % 2U))) & 0xFFFFU;
        if (value > 4095U) { return 0U; }
        sum += value;
    }
    *result = sum / 16U;
    return 1U;
}

int main(void) {
    board_init("06_power");
    board_input(PIN_VIN_OK);
    if (!board_check(neon_crm_peripheral_clock_enable(NEON_CRM_PERIPHERAL_ADC) == NEON_OK &&
                     neon_crm_peripheral_reset(NEON_CRM_PERIPHERAL_ADC) == NEON_OK, "ADC clock/reset")) { return 0; }
    printf("Measure VREFP and edit VREFP_MV (now %lu mV); CH0=VBAT/4, CH1=T19.\n",
           (unsigned long)VREFP_MV);
    for (;;) {
        uint32_t raw0 = 0U, raw1 = 0U;
        uint32_t ok0 = average(0U, &raw0), ok1 = average(1U, &raw1);
        if (ok0 != 0U && ok1 != 0U) {
            uint32_t vbat = (raw0 * VREFP_MV * 4U + 2047U) / 4095U;
            printf("[PASS] VIN_OK=%lu ADC0_avg16=%lu ADC1_avg16=%lu VBAT=%lu mV\n",
                   (unsigned long)board_read(PIN_VIN_OK), (unsigned long)raw0,
                   (unsigned long)raw1, (unsigned long)vbat);
        } else {
            printf("[FAIL] VIN_OK=%lu ADC0_ok=%lu ADC1_ok=%lu\n",
                   (unsigned long)board_read(PIN_VIN_OK), (unsigned long)ok0, (unsigned long)ok1);
        }
        board_delay_ms(1000U);
    }
}
