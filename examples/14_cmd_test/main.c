/**
 * @file main.c
 * @brief All module tests in one firmware, started with one key on UART0 (no Enter).
 *
 * The hardware layer is the one of 13_test_app (hal.h). sim/ runs this file on a PC.
 */
#include <stdio.h>
#include "hal.h"
#include "text.h"
#include "w5500.h"

uint32_t board_key(void); /* common/board.c, or sim/key_sim.c: the next key, 0 = none */

enum { NOT_RUN, PASS, FAIL, SKIP, STOPPED };
#define NONE 0xFFFFFFFFU
#define SHORTED 3U
#define PERSON_MS 60000U /* time for a person to answer or to do the next step */
#define REST_MS 5000U /* charging off before the battery is judged: an empty holder needs 1 s to fall below 3 V */
#define BATTERY_MIN_MV 3000U
#define BATTERY_MAX_MV 4300U
#define TEXT_MAX 256U
#define PACKET 300U

typedef struct { uint32_t key; const char *name, *needs; uint32_t (*run)(void); } test_t;

static uint32_t pending_key; /* the key that stopped a test */
static const char *detail;
static uint32_t detail_value, vref_mv = 3300U, rtc_ok, rtc_at;
static uint32_t reply[TEXT_MAX], reply_count, packet[PACKET];

static uint32_t is_command(uint32_t key);

/* ---- keys and waiting ---- */
static uint32_t read_key(void) {
    (void)hal_ms();
    uint32_t key = board_key();
    return key >= 'A' && key <= 'Z' ? key + 32U : key;
}

/* Return 1 when a command key or SPACE ends the test. Other keys are ignored. */
static uint32_t stop_on(uint32_t key) {
    if (pending_key == 0U && (key == ' ' || is_command(key) != 0U)) { pending_key = key; }
    return pending_key != 0U;
}

/* Return 1 after the full time, 0 when a key stopped it. */
static uint32_t wait(uint32_t ms) {
    uint32_t start = hal_ms();
    do {
        if (stop_on(read_key()) != 0U) { return 0U; }
    } while (hal_ms() - start < ms);
    return 1U;
}

static uint32_t finish(uint32_t status, const char *text, uint32_t value) {
    detail = text;
    detail_value = value;
    return status;
}
static uint32_t stopped(void) { return finish(STOPPED, "stopped by a key", NONE); }

/* Wait for a person: PASS for y, FAIL for n, STOPPED for a command key, 0 when the time is over. */
static uint32_t person(uint32_t ms) {
    uint32_t start = hal_ms();
    do {
        uint32_t key = read_key();
        if (key == 'y') { return finish(PASS, "confirmed by a person", NONE); }
        if (key == 'n') { return finish(FAIL, "rejected by a person", NONE); }
        if (stop_on(key) != 0U) { return stopped(); }
    } while (hal_ms() - start < ms);
    return 0U;
}

static uint32_t ask(const char *question) {
    printf("  %s  y / n\n", question);
    uint32_t answer = person(PERSON_MS);
    return answer != 0U ? answer : finish(FAIL, "no answer in 60 s", NONE);
}

/* ---- automatic tests ---- */
static uint32_t test_power(void) {
    if (hal_vin_ok() != 0U) { return finish(PASS, "24 V present", NONE); }
    if (hal_is_xip() != 0U) { return finish(SKIP, "the XIP build runs on battery, without 24 V", NONE); }
    return finish(FAIL, "VIN_OK = 0: 24 V missing or below 9 V", NONE);
}

static uint32_t eeprom_verify(const uint32_t *expected) {
    uint32_t actual[64];
    if (hal_eeprom_read(0x7FC0U, actual, 64U) == 0U) { return 0U; }
    for (uint32_t i = 0U; i < 64U; ++i) {
        if (actual[i] != expected[i]) { return 0U; }
    }
    return 1U;
}

static uint32_t test_eeprom(void) {
    uint32_t saved[64], pattern[64], ok = 1U;
    if (hal_eeprom_read(0x7FC0U, saved, 64U) == 0U) {
        return finish(FAIL, "no answer from U15: check pin 5 SDA, pin 6 SCL, pin 8 +3V3", NONE);
    }
    for (uint32_t pass = 0U; pass < 2U; ++pass) {
        for (uint32_t i = 0U; i < 64U; ++i) { pattern[i] = (i * 37U + 0x5AU + pass * 0xA5U) & 0xFFU; }
        ok = ok && hal_eeprom_write(0x7FC0U, pattern, 64U) && eeprom_verify(pattern);
    }
    uint32_t restored = hal_eeprom_write(0x7FC0U, saved, 64U) && eeprom_verify(saved);
    if (ok == 0U) { return finish(FAIL, "U15 answers but does not keep the data: check pin 7 WC#", NONE); }
    return restored != 0U ? finish(PASS, "64 bytes written and read, old data restored", NONE)
                          : finish(FAIL, "could not restore the old data", NONE);
}

/* Wait for the next RTC second. Returns 1 and its time, 0 when a key came or nothing changed in 3 s. */
static uint32_t rtc_edge(uint32_t *second, uint32_t *at) {
    uint32_t start = hal_ms(), now = *second;
    while (hal_ms() - start < 3000U) {
        if (stop_on(read_key()) != 0U || hal_rtc_seconds(&now) == 0U) { return 0U; }
        if (now != *second) {
            *at = hal_ms();
            *second = now;
            return 1U;
        }
    }
    return 0U;
}

static uint32_t test_rtc(void) {
    uint32_t second = 0U, begin = 0U, at = 0U;
    if (rtc_ok == 0U) { /* try again, for example after a repair */
        rtc_ok = hal_rtc_start();
        rtc_at = hal_ms();
        if (rtc_ok == 0U) { return finish(FAIL, "cannot start the RTC", NONE); }
    }
    uint32_t age = hal_ms() - rtc_at; /* the new time needs up to 2 s to appear */
    if (age < 2000U && wait(2000U - age) == 0U) { return stopped(); }
    if (hal_rtc_seconds(&second) == 0U) { return finish(FAIL, "cannot read the RTC", NONE); }
    uint32_t running = rtc_edge(&second, &begin), first = second;
    for (uint32_t i = 0U; i < 3U && running != 0U; ++i) { running = rtc_edge(&second, &at); }
    if (pending_key != 0U) { return stopped(); }
    if (running == 0U) { return finish(FAIL, "RTC stopped: check crystal X1", NONE); }
    uint32_t good = (second + 86400U - first) % 86400U == 3U && at - begin >= 2925U && at - begin <= 3075U;
    return finish(good != 0U ? PASS : FAIL, "3 RTC seconds measured as (ms)", at - begin);
}

static uint32_t battery_mv(uint32_t *raw) {
    return hal_adc(0U, raw) != 0U ? (*raw * vref_mv * 4U + 2047U) / 4095U : NONE;
}

static uint32_t test_charger(void) {
    if (hal_is_xip() != 0U) { return finish(SKIP, "charger pins carry the code in the XIP build", NONE); }
    if (hal_chg_pg() != 0U) { return finish(FAIL, "CHG_PG = 1: charger has no +5V, check the 24 V supply", NONE); }
    hal_charge(0U);
    if (wait(1000U) == 0U) { return stopped(); }
    if (hal_chg_stat() == 0U) { return finish(FAIL, "charging off, but CHG_STAT still says charging", NONE); }
    hal_charge(1U);
    for (uint32_t start = hal_ms(); hal_ms() - start < 3000U;) {
        if (hal_vin_ok() == 0U || hal_chg_pg() != 0U) { return finish(FAIL, "24 V was lost during this test", NONE); }
        if (hal_chg_stat() == 0U) { return finish(PASS, "on/off control works, charging", NONE); }
        if (stop_on(read_key()) != 0U) { return stopped(); }
    }
    uint32_t raw = 0U, mv = battery_mv(&raw);
    if (mv != NONE && mv >= 4100U) { return finish(SKIP, "not charging: battery full or not fitted, run test v (mV)", mv); }
    return finish(FAIL, "enabled but not charging: check the battery", NONE);
}

static uint32_t test_232(void) {
    uint32_t good = 0U, byte = 0U;
    for (uint32_t i = 0U; i < 64U && hal_uart_rx(PORT_232, &byte) != 0U; ++i) {}
    for (uint32_t i = 0U; i < 32U; ++i) {
        uint32_t sent = (i * 37U + 0x55U) & 0xFFU, got = 0U;
        (void)hal_uart_tx(PORT_232, sent);
        for (uint32_t start = hal_ms(); got == 0U && hal_ms() - start < 20U;) { got = hal_uart_rx(PORT_232, &byte); }
        good += got != 0U && byte == sent;
        if (stop_on(read_key()) != 0U) { return stopped(); }
    }
    return good == 32U ? finish(PASS, "loopback 32/32 bytes", NONE)
                       : finish(FAIL, "connect J8 pins 7-8. Correct bytes out of 32", good);
}

static uint32_t test_485(void) {
    uint32_t line[16], answer[16], count = 0U;
    if (hal_is_xip() != 0U) { return finish(SKIP, "RS-485 pins carry the code in the XIP build", NONE); }
    for (uint32_t i = 1U; i <= 5U; ++i) {
        text_t text = {line, 0U, 16U};
        text_str(&text, "GSAFE485-");
        text_num(&text, i);
        hal_485_send(line, text.count);
        count = hal_485_listen(answer, text.count, 180U); /* an echo needs about 70 ms */
        uint32_t same = count == text.count;
        for (uint32_t j = 0U; same != 0U && j < count; ++j) { same = answer[j] == line[j]; }
        if (same != 0U) { return finish(PASS, "sent text came back correctly", NONE); }
        if (stop_on(read_key()) != 0U) { return stopped(); }
    }
    return finish(FAIL, "no echo: needs USB-RS485 and uart.py --echo485. Bytes received", count);
}

/* ---- Ethernet ---- */
static const uint32_t mac[6] = {0x02U, 0x47U, 0x53U, 0x41U, 0x46U, 0x45U};

static uint32_t register_test(void) {
    for (uint32_t value = 0x55U; value <= 0xAAU; value += 0x55U) {
        w5500_put8(0U, 0x001BU, value);
        if (w5500_get8(0U, 0x001BU) != value) { return 0U; }
    }
    w5500_put8(0U, 0x001BU, 8U); /* reset value */
    return 1U;
}

static void dhcp_discover(uint32_t xid) {
    text_t text = {packet, 0U, PACKET};
    const uint32_t broadcast[4] = {255U, 255U, 255U, 255U};
    text_char(&text, 1U); text_char(&text, 1U); text_char(&text, 6U); text_char(&text, 0U);
    for (uint32_t i = 0U; i < 4U; ++i) { text_char(&text, xid >> (24U - 8U * i)); }
    text_char(&text, 0U); text_char(&text, 0U); text_char(&text, 0x80U); /* ask for a broadcast answer */
    while (text.count < 28U) { text_char(&text, 0U); }
    for (uint32_t i = 0U; i < 6U; ++i) { text_char(&text, mac[i]); }
    while (text.count < 236U) { text_char(&text, 0U); }
    text_char(&text, 99U); text_char(&text, 130U); text_char(&text, 83U); text_char(&text, 99U);
    text_char(&text, 53U); text_char(&text, 1U); text_char(&text, 1U); /* DISCOVER */
    text_char(&text, 255U);
    while (text.count < PACKET) { text_char(&text, 0U); }
    w5500_put_bytes(w5500_reg(0U), SN_DIPR, broadcast, 4U);
    w5500_put16(w5500_reg(0U), SN_DPORT, 67U);
    uint32_t pointer = w5500_get16(w5500_reg(0U), SN_TX_WR);
    w5500_frame(2U, pointer, 1U, packet, PACKET);
    w5500_put16(w5500_reg(0U), SN_TX_WR, pointer + PACKET);
    w5500_command(0U, CR_SEND);
}

/* Take one datagram and return 1 when it answers our DISCOVER. */
static uint32_t dhcp_offer(uint32_t xid) {
    uint32_t available = w5500_stable16(0U, SN_RX_RSR), head[8];
    if (available < 8U) { return 0U; }
    uint32_t pointer = w5500_get16(w5500_reg(0U), SN_RX_RD);
    w5500_frame(3U, pointer, 0U, head, 8U);
    uint32_t size = (head[6] << 8) | head[7];
    uint32_t whole = size >= 20U && size + 8U <= available;
    if (whole != 0U) { w5500_frame(3U, pointer + 8U, 0U, packet, 20U); }
    else { size = available - 8U; }
    w5500_put16(w5500_reg(0U), SN_RX_RD, pointer + 8U + size);
    w5500_command(0U, CR_RECV);
    return whole != 0U && packet[0] == 2U &&
           ((packet[4] << 24) | (packet[5] << 16) | (packet[6] << 8) | packet[7]) == xid;
}

static uint32_t test_ethernet(void) {
    const uint32_t ip[4] = {192U, 168U, 100U, 200U}, mask[4] = {255U, 255U, 255U, 0U}, none[4] = {0U};
    hal_eth_reset(1U);
    hal_wait_ms(2U);
    hal_eth_reset(0U);
    if (wait(200U) == 0U) { return stopped(); }
    uint32_t version = w5500_get8(0U, 0x0039U);
    if (version != 4U) { return finish(FAIL, "no answer from the W5500, VERSIONR must be 4", version); }
    if (register_test() == 0U) { return finish(FAIL, "W5500 register write/read error", NONE); }
    for (uint32_t start = hal_ms(); (w5500_get8(0U, 0x002EU) & 1U) == 0U;) {
        if (hal_ms() - start >= 5000U) { return finish(FAIL, "W5500 works, but no link: check the LAN cable", NONE); }
        if (stop_on(read_key()) != 0U) { return stopped(); }
    }
    printf("  Link up. Asking for a DHCP answer...\n");
    w5500_put_bytes(0U, 0x0009U, mac, 6U);
    w5500_put_bytes(0U, 0x000FU, none, 4U);
    w5500_put8(w5500_reg(0U), 0U, 2U); /* UDP */
    w5500_put16(w5500_reg(0U), SN_PORT, 68U);
    w5500_command(0U, CR_OPEN);
    for (uint32_t i = 0U; i < 3U; ++i) {
        uint32_t start = hal_ms(), xid = 0x47530000U + (start & 0xFFFFU);
        dhcp_discover(xid);
        while (hal_ms() - start < 1500U) {
            if (dhcp_offer(xid) != 0U) {
                w5500_command(0U, CR_CLOSE);
                printf("  Offered address: %lu.%lu.%lu.%lu\n", (unsigned long)packet[16], (unsigned long)packet[17],
                       (unsigned long)packet[18], (unsigned long)packet[19]);
                return finish(PASS, "link up, packets sent and received (DHCP)", NONE);
            }
            if (stop_on(read_key()) != 0U) { return stopped(); }
        }
    }
    w5500_command(0U, CR_CLOSE);
    w5500_put_bytes(0U, 0x0005U, mask, 4U);
    w5500_put_bytes(0U, 0x000FU, ip, 4U);
    printf("  No DHCP server. Give the PC 192.168.100.x/24 and run: ping 192.168.100.200\n");
    return ask("Does the ping answer?");
}

/* ---- LTE ---- */
/* Send one command and wait for OK or ERROR. Returns 1 for OK. */
static uint32_t at(const char *command, uint32_t timeout) {
    uint32_t byte = 0U, start = hal_ms();
    for (uint32_t i = 0U; i < 512U && hal_uart_rx(PORT_LTE, &byte) != 0U; ++i) {}
    reply_count = 0U;
    for (const char *c = command; *c != '\0'; ++c) { (void)hal_uart_tx(PORT_LTE, (uint32_t)*c); }
    (void)hal_uart_tx(PORT_LTE, '\r');
    while (hal_ms() - start < timeout) {
        if (hal_uart_rx(PORT_LTE, &byte) == 0U) {
            if (stop_on(read_key()) != 0U) { return 0U; }
            continue;
        }
        if (reply_count < TEXT_MAX) { reply[reply_count++] = byte; }
        if (byte != '\n') { continue; }
        if (text_find(reply, reply_count, 0U, "\nOK\r\n") != 0U) { return 1U; }
        if (text_find(reply, reply_count, 0U, "ERROR") != 0U) { return 0U; }
    }
    return 0U;
}

static uint32_t at_until_ok(uint32_t ms) {
    for (uint32_t start = hal_ms(); hal_ms() - start < ms && pending_key == 0U;) {
        if (at("AT", 400U) != 0U) { return 1U; }
    }
    return 0U;
}

/* "+CREG: 0,1" and "+CEREG: 0,5" mean registered. */
static uint32_t registered(const char *command) {
    uint32_t i = at(command, 1000U) != 0U ? text_find(reply, reply_count, 0U, "REG: ") : 0U;
    return i != 0U && i + 2U < reply_count && reply[i + 1U] == ',' && (reply[i + 2U] == '1' || reply[i + 2U] == '5');
}

static uint32_t test_lte(void) {
    uint32_t ready = at_until_ok(2000U), start;
    if (ready == 0U && pending_key == 0U) {
        printf("  Switching the modem on, up to 20 s...\n");
        hal_lte_pwrkey(1U);
        uint32_t full = wait(1000U);
        hal_lte_pwrkey(0U);
        ready = full != 0U && at_until_ok(20000U) != 0U;
    }
    if (pending_key != 0U) { return stopped(); }
    if (ready == 0U) { return finish(FAIL, "modem does not answer AT", NONE); }
    (void)at("ATE0", 500U);
    printf("  Modem answers. Looking for the SIM...\n");
    for (start = hal_ms();;) {
        if (at("AT+CPIN?", 1000U) != 0U && text_find(reply, reply_count, 0U, "READY") != 0U) { break; }
        if (hal_ms() - start >= 10000U) { return finish(FAIL, "modem works, but no SIM found", NONE); }
        if (wait(300U) == 0U) { return stopped(); }
    }
    printf("  SIM ready. Waiting for the network, up to 30 s...\n");
    for (start = hal_ms(); registered("AT+CREG?") == 0U && registered("AT+CEREG?") == 0U;) {
        if (hal_ms() - start >= 30000U) { return finish(FAIL, "SIM found, but not registered on a network", NONE); }
        if (wait(300U) == 0U) { return stopped(); }
    }
    uint32_t level = 0U, i = at("AT+CSQ", 1000U) != 0U ? text_find(reply, reply_count, 0U, "+CSQ: ") : 0U;
    if (pending_key != 0U) { return stopped(); }
    if (i == 0U) { return finish(FAIL, "registered, but no answer to AT+CSQ", NONE); }
    for (; i < reply_count && reply[i] >= '0' && reply[i] <= '9'; ++i) { level = level * 10U + reply[i] - '0'; }
    return finish(PASS, "registered on the network, CSQ", level);
}

/* ---- tests that need a person ---- */
static uint32_t test_led(void) {
    const char *names[LED_COUNT] = {"D7 red", "D7 green", "D8 red", "D8 green", "D9 red", "D9 green", "D13 red"};
    printf("  Order:");
    for (uint32_t i = 0U; i < LED_COUNT; ++i) { printf(" %s,", names[i]); }
    printf(" then all\n  All 7 LEDs work?  y / n\n");
    for (uint32_t start = hal_ms(); hal_ms() - start < PERSON_MS;) {
        for (uint32_t step = 0U; step <= LED_COUNT; ++step) {
            for (uint32_t i = 0U; i < LED_COUNT; ++i) { hal_led(i, i == step || step == LED_COUNT); }
            uint32_t answer = person(step == LED_COUNT ? 800U : 300U);
            if (answer != 0U) { return answer; }
        }
    }
    return finish(FAIL, "no answer in 60 s", NONE);
}

static uint32_t three_times(void (*output)(uint32_t), uint32_t ms) {
    for (uint32_t i = 0U; i < 6U; ++i) {
        output((i & 1U) == 0U);
        uint32_t answer = person(ms);
        if (answer != 0U) { return answer; }
    }
    return 0U;
}

static uint32_t test_buzzer(void) {
    uint32_t answer = three_times(hal_buzzer, 200U);
    return answer != 0U ? answer : ask("Did the buzzer sound 3 times?");
}

static uint32_t test_relay(void) {
    uint32_t answer = three_times(hal_relay, 500U);
    return answer != 0U ? answer : ask("Did the relay click 3 times, with D14 on each time?");
}

/* Every input must be seen released, shorted and released again, one input at a time. */
static uint32_t test_inputs(void) {
    static const char *const names[4] = {"open", "FAULT", "resistor", "SHORTED"};
    uint32_t state[4] = {4U, 4U, 4U, 4U}, candidate[4] = {4U, 4U, 4U, 4U}, repeats[4] = {0U}, stage[4] = {0U};
    printf("  Touch IN1, IN2, IN3, IN4 to GND_ISO, one at a time. The test ends by itself.\n");
    for (uint32_t last = hal_ms(); hal_ms() - last < PERSON_MS;) {
        uint32_t changed = 0U, known = 0U, shorted = 0U, done = 0U;
        for (uint32_t i = 0U; i < 4U; ++i) {
            hal_input_select(i);
            uint32_t answer = person(5U);
            if (answer == FAIL || answer == STOPPED) { return answer; }
            uint32_t value = hal_input_read();
            repeats[i] = value == candidate[i] ? repeats[i] + 1U : 1U;
            candidate[i] = value;
            if (repeats[i] >= 3U && value != state[i]) {
                state[i] = value;
                changed = 1U;
            }
            uint32_t released = state[i] == 0U || state[i] == 2U;
            if ((stage[i] != 1U && stage[i] < 3U && released != 0U) || (stage[i] == 1U && state[i] == SHORTED)) { ++stage[i]; }
            known += state[i] < 4U;
            shorted += state[i] == SHORTED;
            done += stage[i] == 3U;
        }
        if (changed != 0U && known == 4U) {
            last = hal_ms();
            printf(" ");
            for (uint32_t i = 0U; i < 4U; ++i) {
                printf(" IN%lu %s%s", (unsigned long)(i + 1U), names[state[i]], stage[i] == 3U ? " (ok)  " : "  ");
            }
            printf("\n");
        }
        if (shorted == 4U) { return finish(FAIL, "all inputs read shorted: +3V3_ISO missing?", NONE); }
        if (shorted >= 2U) { return finish(FAIL, "inputs connected together, or two wires at once. Inputs shorted", shorted); }
        if (done == 4U) { return finish(PASS, "IN1..IN4 each shorted and released", NONE); }
    }
    for (uint32_t i = 0U; i < 4U; ++i) {
        if (stage[i] != 3U) { return finish(FAIL, "no change for 60 s. Waiting for IN", i + 1U); }
    }
    return finish(FAIL, "no change for 60 s", NONE);
}

/* With 24 V the charger holds VBAT near 4.2 V even without a battery, so charging is off during this test. */
static uint32_t test_battery(void) {
    if (hal_is_xip() != 0U && hal_vin_ok() != 0U) { return finish(SKIP, "remove 24 V: XIP runs on battery only", NONE); }
    uint32_t raw = 0U, shown = 0U, asked = 0U, start = hal_ms(), measured = start - 200U, mv = 0U;
    hal_charge(0U); /* outputs_off() switches it on again */
    printf("  Charging off, wait 5 s\n");
    while (hal_ms() - start < REST_MS + PERSON_MS) {
        if (hal_ms() - measured >= 200U) {
            measured = hal_ms();
            mv = battery_mv(&raw);
            if (mv == NONE) { return finish(FAIL, "ADC gives no result", NONE); }
            if (raw >= 4090U) { return finish(FAIL, "ADC saturated: VREFP too low, adjust VR1", raw); }
            if (mv > shown + 20U || shown > mv + 20U) {
                shown = mv;
                printf("  VBAT %lu mV  (raw %lu, VREFP %lu mV)\n", (unsigned long)mv, (unsigned long)raw, (unsigned long)vref_mv);
            }
        }
        uint32_t key = read_key();
        if ((key == '+' || key == '=') && vref_mv < 3400U) { vref_mv += 10U; shown = 0U; measured -= 200U; }
        if (key == '-' && vref_mv > 2500U) { vref_mv -= 10U; shown = 0U; measured -= 200U; }
        if (stop_on(key) != 0U) { return stopped(); }
        if (hal_ms() - start < REST_MS) { continue; }
        if (mv < BATTERY_MIN_MV) { return finish(FAIL, "battery low or not fitted (mV)", mv); }
        if (asked == 0U) {
            asked = 1U;
            printf("  Same as the multimeter?  y / n   (+ and - change VREFP by 10 mV)\n");
        }
        if (key == 'n') { return finish(FAIL, "differs from the multimeter (mV)", mv); }
        if (key == 'y') {
            if (mv <= BATTERY_MAX_MV) { return finish(PASS, "battery voltage, confirmed by a person (mV)", mv); }
            printf("  More than 4300 mV is not possible: lower VREFP with -\n");
        }
    }
    return finish(FAIL, "no answer in 60 s", NONE);
}

/* ---- commands ---- */
/* Order of "a": automatic tests, then the ones for a person, LTE last because it can take a minute. */
static const test_t tests[] = {
    {'p', "24 V input", "24 V", test_power},
    {'m', "EEPROM", "", test_eeprom},
    {'t', "RTC", "", test_rtc},
    {'c', "Charger", "24 V, battery", test_charger},
    {'2', "RS-232", "wire J8 7-8", test_232},
    {'4', "RS-485", "USB-RS485 with echo", test_485},
    {'e', "Ethernet", "LAN cable", test_ethernet},
    {'l', "LEDs", "y/n", test_led},
    {'b', "Buzzer", "y/n", test_buzzer},
    {'r', "Relay", "y/n", test_relay},
    {'i', "Inputs", "wire to GND_ISO", test_inputs},
    {'v', "Battery ADC", "multimeter, y/n", test_battery},
    {'g', "LTE 4G", "SIM, antenna", test_lte},
};
#define TESTS (sizeof(tests) / sizeof(tests[0]))
static uint32_t results[TESTS];

static uint32_t is_command(uint32_t key) {
    for (uint32_t i = 0U; i < TESTS; ++i) {
        if (tests[i].key == key) { return 1U; }
    }
    return key == 'a' || key == 's' || key == 'h' || key == '?';
}

static void help(void) {
    printf("\nPress one key, no Enter:\n");
    for (uint32_t i = 0U; i < TESTS; ++i) {
        printf("  %c  %-12s %s\n", (int)tests[i].key, tests[i].name, tests[i].needs);
        (void)hal_ms(); /* SysTick wraps while a long text goes out at 19200 baud */
    }
    printf("  a  all tests    s  summary    h  help    SPACE  stop / skip\n");
}

static void summary(void) {
    static const char *const words[] = {"-- not run", "PASS", "FAIL", "SKIP", "-- not run"};
    uint32_t passed = 0U, failed = 0U;
    printf("\n===== SUMMARY =====\n");
    for (uint32_t i = 0U; i < TESTS; ++i) {
        printf("  %c  %-12s %s\n", (int)tests[i].key, tests[i].name, words[results[i]]);
        passed += results[i] == PASS;
        failed += results[i] == FAIL;
        (void)hal_ms();
    }
    printf("===== %s: %lu pass, %lu fail, %lu skipped or not run =====\n",
           passed == TESTS ? "BOARD PASS" : failed != 0U ? "BOARD FAIL" : "NOT COMPLETE", (unsigned long)passed,
           (unsigned long)failed, (unsigned long)(TESTS - passed - failed));
}

static void outputs_off(void) {
    for (uint32_t i = 0U; i < LED_COUNT; ++i) { hal_led(i, 0U); }
    hal_buzzer(0U);
    hal_relay(0U);
    hal_charge(1U);
}

static uint32_t run(uint32_t i) {
    printf("\n--- %s\n", tests[i].name);
    uint32_t status = tests[i].run();
    outputs_off();
    results[i] = status;
    printf("%s %s: %s", status == PASS ? "[PASS]" : status == FAIL ? "[FAIL]" : status == SKIP ? "[SKIP]" : "[STOP]",
           tests[i].name, detail);
    if (detail_value != NONE) { printf(" = %lu", (unsigned long)detail_value); }
    printf("\n");
    return status;
}

static void run_all(void) {
    for (uint32_t i = 0U; i < TESTS; ++i) { results[i] = NOT_RUN; }
    for (uint32_t i = 0U; i < TESTS; ++i) {
        if (run(i) == STOPPED) {
            if (pending_key != ' ') { return; }
            pending_key = 0U; /* SPACE skips one test */
        }
    }
    summary();
}

int main(void) {
    hal_init();
    outputs_off();
    rtc_ok = hal_rtc_start();
    rtc_at = hal_ms();
    help();
    for (;;) {
        uint32_t key = pending_key != 0U ? pending_key : read_key();
        pending_key = 0U;
        if (key == 'a') { run_all(); }
        else if (key == 's') { summary(); }
        else if (key == 'h' || key == '?') { help(); }
        for (uint32_t i = 0U; i < TESTS; ++i) {
            if (tests[i].key == key) { (void)run(i); }
        }
    }
}
