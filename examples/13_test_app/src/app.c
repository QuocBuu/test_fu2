/**
 * @file app.c
 * @brief Module tests, live measurements and the supervision mode of the test app.
 *
 * Each test is a function called from the main loop until it returns a final status. A single call
 * blocks for at most about half a second (RS-485 answer), so alarms and the web page stay alive.
 */
#include "app.h"
#include <stddef.h>
#include <stdio.h>
#include "hal.h"
#include "mqtt.h"
#include "net.h"

enum { NOT_RUN, RUNNING, PASS, FAIL, SKIP, ASK }; /* ASK: a person decides */
enum { T_ETH, T_MQTT, T_POWER, T_BATTERY, T_CHARGER, T_EEPROM, T_RTC, T_232, T_485, T_LTE,
       T_LED, T_BUZZER, T_RELAY, T_SUPERVISION, TEST_COUNT };
enum { EV_START, EV_IN_ALARM, EV_IN_CLEAR, EV_POWER_LOST, EV_POWER_BACK, EV_MON_ON, EV_MON_OFF, EV_MQTT_ECHO,
       EV_LINK_LOST, EV_LINK_BACK, EV_BROKER_LOST, EV_BROKER_BACK, EV_MQTT_LATE,
       EV_LINE_CUT, EV_LINE_FAULT, EV_LINE_OK };

#define NONE 0xFFFFFFFFU
#define SHORTED 3U
enum { OPEN, LINE_FAULT, RESISTOR };
#define LINE_MS 1000U /* a line fault, its end, and a fitted resistor count after this time */
/* D9 during supervision: red blinks for an alarm, steady green is normal. The net names say the opposite:
 * the red LED is on ALM_WAIT, the green one on ALM_WARNING. */
#define D9_ALARM LED_ALM_WAIT
#define D9_NORMAL LED_ALM_WARN
#define EVENTS 32U
#define TEXT_MAX 256U
#define PERSON_MS 60000U /* time to do one manual step */
#define RECONNECT_MS 10000U /* time to connect after a new broker address */
#define REST_MS 10000U /* charging off before the battery is judged: an empty holder needs 1 s to fall below 3 V */
#define DELIVERY_MS 3000U /* time for an alarm to come back from the broker */
#define OUTBOX 16U
#define SETTLE_ROUNDS 5U /* all inputs read 3 times after an alarm, plus the current round and one spare */
#define BATTERY_MIN_MV 3000U
#define BATTERY_MAX_MV 4300U
#define ADC_FULL 4090U

static const char *const test_ids[TEST_COUNT] = {"eth", "mqtt", "power", "battery", "charger", "eeprom", "rtc",
    "rs232", "rs485", "lte", "led", "buzzer", "relay", "supervision"};

typedef struct { uint32_t status, value, ms; const char *detail; } result_t; /* ms: when it was measured */
typedef struct { uint32_t number, ms, code, arg; } event_t;
enum { WAITING, SENT, DELIVERED };
typedef struct { uint32_t number, ms, state; const char *name; } message_t;

static result_t results[TEST_COUNT];
static uint32_t pending, current = NONE, step, step_at, aux, skip_step;
static const char *prompt = "";
static uint32_t prompt_arg;

static uint32_t leds, buzzer, relay, charging = 1U, buzzer_until;
static uint32_t inputs[4] = {0U}, candidate[4], repeats[4], channel, channel_at, scan_rounds;
static uint32_t vin, vin_repeats, battery_bad, adc_ok, raw_battery, raw_t19, battery_mv, vref_mv = 3300U, vref_set, adc_at;
static uint32_t boot_id; /* another number after every start, so the page notices a restart */
static uint32_t supervising, was_supervising, alarms, power_alarm;
static uint32_t fitted, line_faults, fitted_mark[4], line_mark[4]; /* bit per input; fitted = has an end-of-line resistor */
static event_t events[EVENTS];
static uint32_t reconfigured, reconfigured_at, broker_settings; /* counts changes of the broker setting */
static uint32_t event_count, input_message[4], power_message; /* event number of the last alarm message */
static message_t outbox[OUTBOX]; /* alarm messages for the broker, the oldest is overwritten */
static uint32_t outbox_count;
static uint32_t rx232[TEXT_MAX], rx485[TEXT_MAX], reply[TEXT_MAX];
static uint32_t rx232_count, rx485_count, reply_count;
static uint32_t at_busy, at_ok, at_asked, at_since, at_limit, silent, pwrkey_until;

/* ---- outputs, events ---- */
static void set_led(uint32_t index, uint32_t on) {
    leds = on != 0U ? leds | (1UL << index) : leds & ~(1UL << index);
    hal_led(index, on);
}
static void set_leds(uint32_t mask) {
    for (uint32_t i = 0U; i < LED_COUNT; ++i) { set_led(i, (mask >> i) & 1U); }
}
static void set_buzzer(uint32_t on) { buzzer = on; buzzer_until = 0U; hal_buzzer(on); }
static void set_relay(uint32_t on) { relay = on; hal_relay(on); }
static void beep(uint32_t ms) {
    set_buzzer(1U);
    buzzer_until = hal_ms() + ms;
    if (buzzer_until == 0U) { buzzer_until = 1U; }
}

static void event(uint32_t code, uint32_t arg) {
    event_t *e = &events[event_count % EVENTS];
    e->number = ++event_count;
    e->ms = hal_ms();
    e->code = code;
    e->arg = arg;
}

/* Send one alarm message on every wired channel: MQTT, RS-232 and RS-485. Returns its number. */
static uint32_t signal(const char *name) {
    uint32_t line[40];
    text_t text = {line, 0U, 40U};
    text_str(&text, "GSAFE ");
    text_str(&text, name);
    text_char(&text, ' ');
    text_num(&text, event_count);
    text_str(&text, "\r\n");
    if (mqtt_port() != 0U) {
        message_t *m = &outbox[outbox_count++ % OUTBOX];
        m->number = event_count;
        m->ms = hal_ms();
        m->state = WAITING;
        m->name = name;
    }
    for (uint32_t i = 0U; i < text.count; ++i) { (void)hal_uart_tx(PORT_232, line[i]); }
    hal_485_send(line, text.count);
    return event_count;
}

/* One entry for all late deliveries in a row, so they do not push the alarms out of the log. */
static void late_event(void) {
    event_t *newest = &events[(event_count - 1U) % EVENTS];
    if (event_count != 0U && newest->code == EV_MQTT_LATE) { ++newest->arg; } else { event(EV_MQTT_LATE, 1U); }
}

/* Send waiting messages, oldest first. The broker returns each one: that proves the delivery. */
static void outbox_poll(uint32_t now) {
    uint32_t first = outbox_count < OUTBOX ? 0U : outbox_count - OUTBOX, echo = mqtt_echo(), up = mqtt_connected();
    for (uint32_t i = first; i < outbox_count; ++i) {
        message_t *m = &outbox[i % OUTBOX];
        if (m->state == SENT && m->number == echo) {
            m->state = DELIVERED;
            if (now - m->ms <= DELIVERY_MS) { event(EV_MQTT_ECHO, now - m->ms); } else { late_event(); }
        } else if (m->state == SENT && up == 0U) {
            m->state = WAITING; /* perhaps lost with the connection: send again */
        } else if (m->state == WAITING && up != 0U) {
            if (mqtt_event(m->name, m->number) == 0U) { return; }
            m->state = SENT;
        }
    }
}

/* Did message number reach the broker? Without a configured broker nothing is expected. */
enum { NO, NOT_YET, YES };
static uint32_t delivered(uint32_t number) {
    if (mqtt_port() == 0U) { return YES; }
    for (uint32_t i = 0U; i < OUTBOX && i < outbox_count; ++i) {
        if (outbox[i].number == number && number != 0U) {
            return outbox[i].state == DELIVERED ? YES : hal_ms() - outbox[i].ms <= DELIVERY_MS ? NOT_YET : NO;
        }
    }
    return NO;
}

/* ---- live measurements ---- */
static void input_changed(uint32_t i, uint32_t before) {
    static const char *const names[4] = {"ALARM-IN1", "ALARM-IN2", "ALARM-IN3", "ALARM-IN4"};
    if (supervising == 0U) { return; }
    if (inputs[i] == SHORTED) {
        alarms |= 1UL << i;
        event(EV_IN_ALARM, i + 1U);
        input_message[i] = signal(names[i]);
        beep(500U);
    } else if (before == SHORTED) {
        alarms &= ~(1UL << i);
        event(EV_IN_CLEAR, i + 1U);
        input_message[i] = signal("CLEAR");
    }
    set_relay(alarms != 0U);
}

/* How long a condition has lasted. *mark is 0 while it is false, otherwise an odd start time. */
static uint32_t lasts(uint32_t *mark, uint32_t condition, uint32_t now) {
    if (condition == 0U) { *mark = 0U; return 0U; }
    if (*mark == 0U) { *mark = now | 1U; }
    return (now | 1U) - *mark;
}

static uint32_t line_kind[4]; /* event code of the reported fault, valid while its bit in line_faults is set */

/* An input with an end-of-line resistor that opens has a cut wire. The relay stays reserved for alarms. */
static void check_lines(uint32_t now) {
    static const char *const cut[4] = {"LINE-CUT-IN1", "LINE-CUT-IN2", "LINE-CUT-IN3", "LINE-CUT-IN4"};
    static const char *const bad[4] = {"LINE-FAULT-IN1", "LINE-FAULT-IN2", "LINE-FAULT-IN3", "LINE-FAULT-IN4"};
    static const char *const good[4] = {"LINE-OK-IN1", "LINE-OK-IN2", "LINE-OK-IN3", "LINE-OK-IN4"};
    if (supervising == 0U || current == T_SUPERVISION) { return; } /* that test works without resistors */
    for (uint32_t i = 0U; i < 4U; ++i) {
        uint32_t bit = 1UL << i, state = inputs[i];
        if (lasts(&fitted_mark[i], state == RESISTOR && (fitted & bit) == 0U, now) >= LINE_MS) { fitted |= bit; }
        uint32_t kind = state == LINE_FAULT ? EV_LINE_FAULT : state == OPEN && (fitted & bit) != 0U ? EV_LINE_CUT : EV_LINE_OK;
        uint32_t known = (line_faults & bit) == 0U ? EV_LINE_OK : line_kind[i];
        if (lasts(&line_mark[i], state != SHORTED && kind != known, now) < LINE_MS) { continue; }
        line_faults = kind == EV_LINE_OK ? line_faults & ~bit : line_faults | bit;
        line_kind[i] = kind;
        line_mark[i] = 0U;
        event(kind, i + 1U);
        (void)signal(kind == EV_LINE_OK ? good[i] : kind == EV_LINE_CUT ? cut[i] : bad[i]);
        if (kind != EV_LINE_OK) { beep(500U); }
    }
}

static void scan_inputs(uint32_t now) {
    if (now - channel_at < 5U) { return; }
    uint32_t value = hal_input_read();
    repeats[channel] = value == candidate[channel] ? repeats[channel] + 1U : 1U;
    candidate[channel] = value;
    if (value != inputs[channel] && repeats[channel] >= 3U) {
        uint32_t before = inputs[channel];
        inputs[channel] = value;
        input_changed(channel, before);
    }
    channel = (channel + 1U) % 4U;
    if (channel == 0U) { ++scan_rounds; }
    hal_input_select(channel);
    channel_at = hal_ms();
}

static void power_changed(void) {
    power_alarm = vin == 0U;
    event(vin != 0U ? EV_POWER_BACK : EV_POWER_LOST, 0U);
    power_message = signal(vin != 0U ? "POWER-BACK" : "POWER-LOST");
    beep(300U);
}

static void scan_power(uint32_t now) {
    uint32_t value = hal_vin_ok();
    vin_repeats = value != vin ? vin_repeats + 1U : 0U;
    if (vin_repeats >= 20U) {
        vin = value;
        vin_repeats = 0U;
        if (supervising != 0U) { power_changed(); }
    }
    if (now - adc_at >= 500U) {
        adc_at = now;
        adc_ok = hal_adc(0U, &raw_battery);
        (void)hal_adc(1U, &raw_t19);
        battery_mv = (raw_battery * vref_mv * 4U + 2047U) / 4095U; /* divider 300k/100k */
        uint32_t good = adc_ok != 0U && raw_battery < ADC_FULL && battery_mv >= BATTERY_MIN_MV && battery_mv <= BATTERY_MAX_MV;
        battery_bad = good != 0U ? 0U : battery_bad + 1U;
    }
}

/* A Pass that a live measurement contradicts becomes a Fail, and stays so until the test runs again. */
static void contradict(uint32_t test, const char *detail, uint32_t value) {
    if (results[test].status != PASS) { return; }
    results[test].status = FAIL;
    results[test].detail = detail;
    results[test].value = value;
    results[test].ms = hal_ms();
    printf("[FAIL] %s: %s\n", test_ids[test], detail);
}

/* Log a connection that was up before: returns the new state. */
static uint32_t track(uint32_t was, uint32_t up, uint32_t lost, uint32_t back) {
    enum { UP = 1, LOST = 2 };
    if (up == 0U && was == UP) { event(lost, 0U); return LOST; }
    if (up != 0U && was == LOST) { event(back, 0U); }
    return up != 0U ? UP : was;
}

static void check_passes(uint32_t now) {
    static uint32_t link_state, broker_state;
    uint32_t link = net_info()->link, broker = link != 0U && mqtt_connected() != 0U;
    link_state = track(link_state, link, EV_LINK_LOST, EV_LINK_BACK);
    if (link == 0U) { contradict(T_ETH, "LAN link was lost after this test passed", NONE); }
    if (net_info()->dhcp == 0U) { contradict(T_ETH, "The IP address was lost after this test passed", NONE); }

    /* A new broker address drops the connection on purpose: give it time to connect. */
    if (link == 0U || broker != 0U || now - reconfigured_at >= RECONNECT_MS) { reconfigured = 0U; }
    if (reconfigured == 0U) {
        broker_state = track(broker_state, broker, EV_BROKER_LOST, EV_BROKER_BACK);
        if (broker == 0U) { contradict(T_MQTT, "Broker connection was lost after this test passed", NONE); }
    }

    /* The supervision test asks for 24 V off. vin_repeats: 24 V is just changing. */
    if (vin == 0U && vin_repeats == 0U && current != T_SUPERVISION) {
        contradict(T_POWER, "24 V was lost after this test passed", NONE);
    }
    if (battery_bad >= 3U) { /* 1.5 s, not one bad sample */
        if (adc_ok == 0U) {
            contradict(T_BATTERY, "ADC stopped after this test passed", NONE);
        } else {
            contradict(T_BATTERY, "Battery went out of range after this test passed (mV)", battery_mv);
        }
    }
}

/* Rough charge level of a resting Li-ion cell. */
static uint32_t battery_percent(void) {
    static const uint32_t mv[] = {3000U, 3450U, 3600U, 3700U, 3750U, 3800U, 3870U, 3950U, 4050U, 4180U};
    static const uint32_t percent[] = {0U, 5U, 10U, 20U, 30U, 45U, 60U, 75U, 88U, 100U};
    if (battery_mv <= mv[0]) { return 0U; }
    for (uint32_t i = 1U; i < 10U; ++i) {
        if (battery_mv < mv[i]) {
            return percent[i - 1U] + (battery_mv - mv[i - 1U]) * (percent[i] - percent[i - 1U]) / (mv[i] - mv[i - 1U]);
        }
    }
    return 100U;
}

static void supervise(uint32_t on) {
    if (on == supervising) { return; }
    supervising = on;
    alarms = 0U;
    power_alarm = 0U;
    fitted = line_faults = 0U;
    for (uint32_t i = 0U; i < 4U; ++i) { fitted_mark[i] = line_mark[i] = 0U; }
    set_relay(0U); /* from here on it follows the alarms */
    set_buzzer(0U);
    event(on != 0U ? EV_MON_ON : EV_MON_OFF, 0U);
    for (uint32_t i = 0U; on != 0U && i < 4U; ++i) {
        if (inputs[i] == SHORTED) { input_changed(i, 0U); }
    }
    if (on != 0U && vin == 0U) { power_changed(); }
    if (on == 0U) { set_leds(0U); }
}

static void show_supervision(uint32_t now) {
    uint32_t blink = (now / 250U) & 1U;
    uint32_t mask = 1UL << (vin != 0U ? LED_USE_PWR : LED_USE_BAT);
    mask |= 1UL << (battery_mv >= 3400U ? LED_BAT_ON : LED_BAT_OFF);
    if (alarms != 0U || power_alarm != 0U) { mask |= blink << D9_ALARM; } else { mask |= 1UL << D9_NORMAL; }
    if (mask != leds) { set_leds(mask); }
}

/* ---- LTE ---- */
/* Send one AT command. at_poll() collects the answer; at_busy falls when it is complete or late. */
static void at_send(const uint32_t *data, uint32_t count, uint32_t timeout) {
    uint32_t byte = 0U;
    for (uint32_t i = 0U; i < 512U && hal_uart_rx(PORT_LTE, &byte) != 0U; ++i) {}
    reply_count = 0U;
    for (uint32_t i = 0U; i < count; ++i) { (void)hal_uart_tx(PORT_LTE, data[i]); }
    (void)hal_uart_tx(PORT_LTE, '\r');
    at_busy = 1U;
    at_ok = 0U;
    at_since = hal_ms();
    at_limit = timeout;
}

static void at_poll(void) {
    uint32_t byte = 0U, last = hal_ms(), start = last;
    if (at_busy == 0U) { return; }
    /* A burst has begun: stay until 3 ms of silence, the UART FIFO holds only about 1 ms. */
    for (uint32_t got = 0U; at_busy != 0U && hal_ms() - start < 50U;) {
        if (hal_uart_rx(PORT_LTE, &byte) == 0U) {
            if (got == 0U || hal_ms() - last >= 3U) { break; }
            continue;
        }
        got = 1U;
        last = hal_ms();
        if (reply_count < TEXT_MAX) { reply[reply_count++] = byte; }
        if (byte == '\n') {
            at_ok = text_find(reply, reply_count, 0U, "\nOK\r\n") != 0U;
            if (at_ok != 0U || text_find(reply, reply_count, 0U, "ERROR") != 0U) { at_busy = 0U; }
        }
    }
    if (hal_ms() - at_since >= at_limit) { at_busy = 0U; }
}

/* For a test step: returns 0 until the command is finished, then at_ok and reply are valid. */
static uint32_t ask(const char *s, uint32_t timeout) {
    if (at_asked == 0U) {
        uint32_t line[32];
        text_t text = {line, 0U, 32U};
        text_str(&text, s);
        at_send(line, text.count, timeout);
        at_asked = 1U;
        return 0U;
    }
    if (at_busy != 0U) { return 0U; }
    at_asked = 0U;
    silent = reply_count == 0U ? silent + 1U : 0U;
    return 1U;
}

/* "+CREG: 0,1" and "+CEREG: 0,5" mean registered. */
static uint32_t registered(void) {
    uint32_t i = text_find(reply, reply_count, 0U, "REG: ");
    if (at_ok == 0U || i == 0U || i + 2U >= reply_count) { return 0U; }
    return reply[i + 1U] == ',' && (reply[i + 2U] == '1' || reply[i + 2U] == '5');
}

/* ---- tests ---- */
static uint32_t finish(uint32_t status, const char *detail, uint32_t value) {
    results[current].detail = detail;
    results[current].value = value;
    return status;
}
static uint32_t elapsed(void) { return hal_ms() - step_at; }
static uint32_t next(uint32_t value) {
    step = value;
    step_at = hal_ms();
    return RUNNING;
}

static uint32_t test_eth(void) {
    if (net_info()->version != 4U) { return finish(FAIL, "No answer from W5500, VERSIONR must be 4", net_info()->version); }
    if (net_info()->link == 0U) { return finish(FAIL, "No link: check the LAN cable", NONE); }
    if (net_info()->dhcp == 0U) { return elapsed() < 15000U ? RUNNING : finish(FAIL, "Link up, but no IP address", NONE); }
    return finish(PASS, net_info()->dhcp == 1U ? "Link up, IP from DHCP" : "Link up, static IP", NONE);
}

static uint32_t test_mqtt(void) {
    if (mqtt_port() == 0U) { return finish(SKIP, "Broker not set: run server.py", NONE); }
    if (step == 0U) {
        if (mqtt_connected() != 0U) {
            aux = 700000U + hal_ms() % 100000U;
            if (mqtt_event("TEST", aux) != 0U) { return next(1U); }
        }
        return elapsed() < 8000U ? RUNNING : finish(FAIL, "Cannot connect to the broker", NONE);
    }
    if (mqtt_echo() == aux) { return finish(PASS, "Round trip through the broker (ms)", elapsed()); }
    return elapsed() < 3000U ? RUNNING : finish(FAIL, "Broker did not return the message", NONE);
}

static uint32_t test_power(void) {
    if (hal_vin_ok() != 0U) { return finish(PASS, "24 V present", NONE); }
    if (hal_is_xip() != 0U) { return finish(SKIP, "XIP build runs on battery, without 24 V", NONE); }
    return finish(FAIL, "VIN_OK = 0: 24 V missing or below 9 V", NONE);
}

/* With 24 V the charger holds VBAT near 4.2 V even without a battery, so measure with charging off. */
static uint32_t test_battery(void) {
    if (hal_is_xip() != 0U && hal_vin_ok() != 0U) {
        return finish(SKIP, "Remove 24 V: XIP runs on battery only", NONE); /* the charger cannot be switched off here */
    }
    if (vref_set == 0U) { return finish(SKIP, "Enter the measured VREFP first", NONE); }
    if (adc_ok == 0U) { return finish(FAIL, "ADC gives no result", NONE); }
    if (raw_battery >= ADC_FULL) { return finish(FAIL, "ADC saturated: VREFP too low, adjust VR1", raw_battery); }
    if (battery_mv < BATTERY_MIN_MV) { return finish(FAIL, "Battery low or not fitted (mV)", battery_mv); }
    if (battery_mv > BATTERY_MAX_MV) { return finish(FAIL, "Battery reads too high: measure VREFP again (mV)", battery_mv); }
    if (step == 0U && hal_is_xip() == 0U && hal_chg_pg() == 0U) {
        hal_charge(0U); /* stop_test() switches it on again */
        return next(1U);
    }
    if (step == 1U && elapsed() < REST_MS) { return RUNNING; }
    return finish(PASS, step == 1U ? "Battery voltage after 10 s without charging (mV)" : "Battery voltage (mV)", battery_mv);
}

static uint32_t test_charger(void) {
    if (hal_is_xip() != 0U) { return finish(SKIP, "Charger pins are not available in the XIP build", NONE); }
    if (step == 0U) {
        if (hal_chg_pg() != 0U) { return finish(FAIL, "CHG_PG = 1: charger has no +5V, check the 24 V supply", NONE); }
        hal_charge(0U);
        return next(1U);
    }
    if (hal_vin_ok() == 0U || hal_chg_pg() != 0U) { return finish(FAIL, "24 V was lost during this test", NONE); }
    if (step == 1U) {
        if (elapsed() < 1000U) { return RUNNING; }
        uint32_t off = hal_chg_stat();
        hal_charge(1U);
        charging = 1U;
        return off != 0U ? next(2U) : finish(FAIL, "Charging off, but CHG_STAT still says charging", NONE);
    }
    if (hal_chg_stat() == 0U) { return finish(PASS, "On/off control works, charging", NONE); }
    if (elapsed() < 3000U) { return RUNNING; }
    if (battery_mv >= 4100U) { return finish(SKIP, "Not charging: battery full or not fitted. Run the battery test (mV)", battery_mv); }
    return finish(FAIL, "Enabled but not charging: check the battery", NONE);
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
    if (hal_eeprom_read(0x7FC0U, saved, 64U) == 0U) { return finish(FAIL, "No answer from EEPROM U15: check pin 5 SDA, pin 6 SCL, pin 8 +3V3", NONE); }
    for (uint32_t pass = 0U; pass < 2U; ++pass) {
        for (uint32_t i = 0U; i < 64U; ++i) { pattern[i] = (i * 37U + 0x5AU + pass * 0xA5U) & 0xFFU; }
        ok = ok && hal_eeprom_write(0x7FC0U, pattern, 64U) && eeprom_verify(pattern);
    }
    uint32_t restored = hal_eeprom_write(0x7FC0U, saved, 64U) && eeprom_verify(saved);
    if (ok == 0U) { return finish(FAIL, "EEPROM U15 answers, but does not keep the data: check pin 7 WC#", NONE); }
    return restored != 0U ? finish(PASS, "64 bytes written and read, old data restored", NONE)
                          : finish(FAIL, "Could not restore the old data", NONE);
}

static uint32_t test_rtc(void) {
    static uint32_t begin_second, begin_ms, last_second, last_ms;
    uint32_t second = 0U;
    if (hal_rtc_seconds(&second) == 0U) { return finish(FAIL, "Cannot read the RTC", NONE); }
    if (step == 0U) {
        aux = second;
        return next(1U);
    }
    if (step == 1U) { /* start on a second edge */
        if (second != aux) {
            begin_second = second;
            begin_ms = last_ms = hal_ms();
            last_second = second;
            return next(2U);
        }
        return elapsed() < 3000U ? RUNNING : finish(FAIL, "RTC stopped: check crystal X1", NONE);
    }
    if (second != last_second) {
        last_second = second;
        last_ms = hal_ms();
    }
    if (hal_ms() - last_ms > 3000U) { return finish(FAIL, "RTC stopped during the test: check crystal X1", NONE); }
    uint32_t passed = (second + 86400U - begin_second) % 86400U, measured = hal_ms() - begin_ms;
    if (passed < 10U && measured < 13000U) { return RUNNING; }
    return finish(passed == 10U && measured >= 9750U && measured <= 10250U ? PASS : FAIL, "10 RTC seconds measured as (ms)", measured);
}

/* aux = bytes that came back correctly. */
static uint32_t test_232(void) {
    uint32_t byte = 0U;
    if (step == 0U) { aux = 0U; }
    for (uint32_t i = 0U; i < 64U && hal_uart_rx(PORT_232, &byte) != 0U; ++i) {}
    for (uint32_t i = step; i < step + 4U; ++i) { /* 4 bytes per call: without the wire each one waits 20 ms */
        uint32_t sent = (i * 37U + 0x55U) & 0xFFU, start = hal_ms(), got = 0U;
        (void)hal_uart_tx(PORT_232, sent);
        while (got == 0U && hal_ms() - start < 20U) { got = hal_uart_rx(PORT_232, &byte); }
        aux += got != 0U && byte == sent;
    }
    if (step < 28U) { return next(step + 4U); }
    return aux == 32U ? finish(PASS, "Loopback 32/32 bytes", NONE)
                       : finish(FAIL, "Connect J8 pins 7-8. Correct bytes out of 32", aux);
}

static uint32_t test_485(void) {
    if (hal_is_xip() != 0U) { return finish(SKIP, "RS-485 is not available in the XIP build", NONE); }
    uint32_t line[16];
    text_t text = {line, 0U, 16U};
    text_str(&text, "GSAFE485-");
    text_num(&text, ++step);
    hal_485_send(line, text.count);
    rx485_count = hal_485_listen(rx485, text.count, 180U); /* an echo needs about 70 ms */
    uint32_t same = rx485_count == text.count;
    for (uint32_t i = 0U; same != 0U && i < text.count; ++i) { same = rx485[i] == line[i]; }
    if (same != 0U) { return finish(PASS, "Sent text came back correctly", NONE); }
    if (step < 12U) { return RUNNING; }
    return finish(FAIL, "Needs a USB-RS485 adapter and echo485.py. Bytes received", rx485_count);
}

/* aux = start of the wait for the network. */
static uint32_t test_lte(void) {
    switch (step) {
        case 0U:
            if (ask("AT", 400U) == 0U) { return RUNNING; }
            if (at_ok != 0U) { return next(3U); }
            if (elapsed() < 2000U) { return RUNNING; }
            hal_lte_pwrkey(1U);
            return next(1U);
        case 1U:
            if (elapsed() < 1000U) { return RUNNING; }
            hal_lte_pwrkey(0U);
            return next(2U);
        case 2U:
            if (ask("AT", 400U) == 0U) { return RUNNING; }
            if (at_ok != 0U) { return next(3U); }
            return elapsed() < 20000U ? RUNNING : finish(FAIL, "Modem does not answer AT", NONE);
        case 3U: return ask("ATE0", 500U) != 0U ? next(4U) : RUNNING;
        case 4U:
            if (ask("AT+CPIN?", 1000U) == 0U) { return RUNNING; }
            if (at_ok != 0U && text_find(reply, reply_count, 0U, "READY") != 0U) {
                aux = hal_ms();
                return next(5U);
            }
            if (silent >= 4U) { return finish(FAIL, "Modem stopped answering while looking for the SIM", NONE); }
            return elapsed() < 10000U ? RUNNING : finish(FAIL, "Modem works, but no SIM found", NONE);
        case 5U:
        case 6U:
            if (ask(step == 5U ? "AT+CREG?" : "AT+CEREG?", 1000U) == 0U) { return RUNNING; }
            if (registered() != 0U) { return next(7U); }
            if (silent >= 4U) { return finish(FAIL, "Modem stopped answering while waiting for the network", NONE); }
            if (hal_ms() - aux >= 30000U) { return finish(FAIL, "SIM found, but not registered on a network", NONE); }
            return next(11U - step);
        default: {
            uint32_t signal_level = 0U;
            if (ask("AT+CSQ", 1000U) == 0U) { return RUNNING; }
            for (uint32_t i = text_find(reply, reply_count, 0U, "+CSQ: ");
                 i != 0U && i < reply_count && reply[i] >= '0' && reply[i] <= '9'; ++i) {
                signal_level = signal_level * 10U + reply[i] - '0';
            }
            return finish(PASS, "SIM registered on the network, CSQ", signal_level);
        }
    }
}

static uint32_t test_led(void) {
    if (elapsed() < 400U && step != 0U) { return RUNNING; }
    if (step < 2U * LED_COUNT) {
        set_leds(1UL << (step % LED_COUNT));
        return next(step + 1U);
    }
    set_leds((1UL << LED_COUNT) - 1U);
    return finish(ASK, "Did the 7 LEDs light one by one, then all together?", NONE);
}

static uint32_t test_buzzer(void) {
    if (elapsed() < 300U && step != 0U) { return RUNNING; }
    set_buzzer(step == 0U || step == 2U || step == 4U);
    return step < 5U ? next(step + 1U) : finish(ASK, "Did the buzzer sound 3 times?", NONE);
}

static uint32_t test_relay(void) {
    if (elapsed() < 800U && step != 0U) { return RUNNING; }
    set_relay((step & 1U) == 0U && step < 6U);
    return step < 6U ? next(step + 1U) : finish(ASK, "Did the relay switch 3 times, with D14 following?", NONE);
}

/* One guided run: IN1..IN4 alarm and clear, then 24 V off and on. With a broker, every step needs its own
 * echo from it. aux = time mark of another input that is not open. */
static uint32_t test_supervision(void) {
    static const char *const not_open_before[4] = {"", "Must be open before the start, but reads Fault: IN",
        "Must be open before the start, but reads Resistor: IN", "Must be open before the start, but reads Shorted: IN"};
    static const char *const not_open_after[4] = {"", "Must be open again after removing the wire, but reads Fault: IN",
        "Must be open again after removing the wire, but reads Resistor: IN", ""};
    static uint32_t settings, own_mark, open_mark, settled_at;
    uint32_t input = (step - 1U) / 2U, status = RUNNING, now = hal_ms(), other = 0U, moved = 0U;
    if (step == 0U) {
        if (inputs[0] == SHORTED && inputs[1] == SHORTED && inputs[2] == SHORTED && inputs[3] == SHORTED) {
            return finish(FAIL, "All 4 inputs read shorted: check +3V3_ISO", NONE);
        }
        for (uint32_t i = 0U; i < 4U; ++i) {
            if (inputs[i] != 0U) { return finish(FAIL, not_open_before[inputs[i]], i + 1U); }
        }
        was_supervising = supervising;
        settings = broker_settings;
        supervise(1U);
        skip_step = 0U;
        aux = own_mark = open_mark = 0U;
        settled_at = NONE;
        return next(1U);
    }
    if (skip_step != 0U) {
        status = finish(FAIL, "Abandoned by the tester at step", step);
    } else if (settings != broker_settings) { /* otherwise the result would claim MQTT for steps without it */
        status = finish(FAIL, "The MQTT broker setting changed during this test. Start the test again", NONE);
    } else if (step <= 8U) {
        /* Asked to remove the wire, the tester may already hold it on the next input. */
        moved = (step & 1U) == 0U && inputs[input] == 0U && input < 3U && inputs[input + 1U] == SHORTED;
        for (uint32_t i = 0U; i < 4U; ++i) {
            if (moved != 0U && i == input + 1U) { continue; }
            if (i != input && inputs[i] != 0U) { other = i + 1U; }
            /* Only the previous input may be touched again, while the wire is taken away. */
            if (i != input && i + 1U != input && inputs[i] == SHORTED) {
                status = finish(FAIL, "Wrong pin, or inputs connected together. Alarm on channel", i + 1U);
                break;
            }
        }
        if (lasts(&aux, other != 0U, now) >= 1000U && status == RUNNING) {
            status = finish(FAIL, inputs[other - 1U] == SHORTED ? "Wrong pin, or inputs connected together. Alarm on channel"
                                                                : "Another input is not open. Channel", other);
        }
    }
    if (status != RUNNING) {
        /* failed above */
    } else if (step <= 8U && (step & 1U) == 1U) {
        prompt = "Connect to GND_ISO (J6 pin 4): IN";
        prompt_arg = input + 1U;
        if ((alarms & (1UL << input)) == 0U || relay == 0U) {
            settled_at = NONE;
            if (elapsed() > PERSON_MS) {
                status = finish(FAIL, "No alarm within 60 s. Check the wire to J6 pin 4 and the input circuit of IN", input + 1U);
            }
        } else {
            /* Inputs connected together do not change in the same scan: read all of them again first. */
            if (settled_at == NONE) { settled_at = scan_rounds; }
            uint32_t sent = delivered(input_message[input]);
            if (sent == NO) { status = finish(FAIL, "Alarm did not reach the MQTT broker, channel", input + 1U); }
            if (sent == YES && other == 0U && scan_rounds - settled_at >= SETTLE_ROUNDS) {
                settled_at = NONE;
                return next(step + 1U);
            }
        }
    } else if (step <= 8U) {
        prompt = "Alarm detected. Remove the wire from IN";
        prompt_arg = input + 1U;
        /* A contact that bounces is not a removed wire: it must stay open for a while. */
        uint32_t open_ms = lasts(&open_mark, inputs[input] == 0U, now);
        if (inputs[input] == 0U && (relay == 0U || moved != 0U) && other == 0U) {
            uint32_t sent = delivered(input_message[input]);
            if (sent == YES && open_ms >= 500U) {
                own_mark = open_mark = 0U;
                return next(hal_is_xip() != 0U && step == 8U ? 11U : step + 1U);
            }
            if (sent == NO) { status = finish(FAIL, "End of the alarm did not reach the MQTT broker, channel", input + 1U); }
        } else if (lasts(&own_mark, inputs[input] != 0U && inputs[input] != SHORTED, now) >= 2000U) {
            status = finish(FAIL, not_open_after[inputs[input]], input + 1U);
        } else if (elapsed() > PERSON_MS) {
            status = finish(FAIL, "Still shorted after 60 s. Remove the wire, or check the input circuit of IN", input + 1U);
        }
    } else if (step <= 10U) {
        uint32_t want = step - 9U;
        prompt = want == 0U ? "Switch the 24 V supply off (keep J6 plugged in, the board runs on battery)"
                            : "Running on battery. Switch the 24 V supply back on";
        prompt_arg = NONE;
        if (vin == want && power_alarm != want) {
            uint32_t sent = delivered(power_message);
            if (sent == YES) { return next(step + 1U); }
            if (sent == NO) {
                status = finish(FAIL, want == 0U ? "The alarm for 24 V lost did not reach the MQTT broker"
                                                 : "The message for 24 V restored did not reach the MQTT broker", NONE);
            }
        } else if (elapsed() > PERSON_MS) {
            status = finish(FAIL, want == 0U ? "24 V still present after 60 s. Switch it off, or check VIN_OK"
                                             : "24 V not back after 60 s. Check the supply and VIN_OK", NONE);
        }
    } else {
        status = mqtt_port() != 0U ? finish(PASS, "4 inputs, relay, power and MQTT all correct", NONE)
                                   : finish(PASS, "4 inputs, relay and power correct (no MQTT broker set)", NONE);
    }
    if (status != RUNNING) { supervise(was_supervising); }
    return status;
}

static uint32_t (*const tests[TEST_COUNT])(void) = {test_eth, test_mqtt, test_power, test_battery, test_charger,
    test_eeprom, test_rtc, test_232, test_485, test_lte, test_led, test_buzzer, test_relay, test_supervision};

/* Manual outputs must not disturb a test. During supervision they follow the alarms. */
static void outputs_off(void) {
    if (supervising != 0U) { return; }
    set_leds(0U);
    set_buzzer(0U);
    set_relay(0U);
}

static void stop_test(void) {
    if (current == NONE) { return; }
    results[current].ms = hal_ms();
    if (current == T_LED && supervising == 0U) { set_leds(0U); }
    if (current == T_BUZZER) { set_buzzer(0U); }
    if (current == T_RELAY) { set_relay(alarms != 0U); }
    if (current == T_CHARGER) { hal_charge(1U); charging = 1U; }
    if (current == T_BATTERY) { hal_charge(charging); }
    if (current == T_LTE) { hal_lte_pwrkey(0U); at_busy = 0U; }
    at_asked = 0U;
    prompt = "";
    prompt_arg = NONE;
    current = NONE;
}

static void run_tests(void) {
    if (current == NONE) {
        for (uint32_t i = 0U; i < TEST_COUNT && current == NONE; ++i) {
            if ((pending & (1UL << i)) != 0U) { current = i; }
        }
        if (current == NONE) { return; }
        pending &= ~(1UL << current);
        results[current].status = RUNNING;
        results[current].detail = "";
        results[current].value = NONE;
        silent = 0U;
        outputs_off();
        (void)next(0U);
    }
    if (results[current].status == ASK) { return; }
    uint32_t status = tests[current]();
    results[current].status = status;
    if (status != RUNNING && status != ASK) {
        printf("[%s] %s\n", status == PASS ? "PASS" : status == FAIL ? "FAIL" : "SKIP", test_ids[current]);
        stop_test();
    }
}

/* ---- commands ---- */
static uint32_t is(const uint32_t *data, uint32_t count, const char *s) {
    uint32_t i = 0U;
    while (s[i] != '\0' && i < count && data[i] == (uint32_t)s[i]) { ++i; }
    return s[i] == '\0' && i == count;
}

static uint32_t hex_digit(uint32_t c) {
    if (c >= '0' && c <= '9') { return c - '0'; }
    c |= 32U;
    return c >= 'a' && c <= 'f' ? c - 'a' + 10U : NONE;
}

/* Parse a decimal number that fills the whole field. */
static uint32_t number(const uint32_t *data, uint32_t count, uint32_t *value) {
    uint32_t v = 0U;
    if (count == 0U || count > 9U) { return 0U; }
    for (uint32_t i = 0U; i < count; ++i) {
        if (data[i] < '0' || data[i] > '9') { return 0U; }
        v = v * 10U + data[i] - '0';
    }
    *value = v;
    return 1U;
}

static uint32_t command_mqtt(const uint32_t *text, uint32_t count, uint32_t port, uint32_t id) {
    uint32_t ip[4] = {0U}, part = 0U, begin = 0U;
    for (uint32_t i = 0U; i <= count; ++i) {
        if (i < count && text[i] != '.') { continue; }
        if (part >= 4U || number(&text[begin], i - begin, &ip[part]) == 0U || ip[part] > 255U) { return 0U; }
        ++part;
        begin = i + 1U;
    }
    if (part != 4U || port > 65535U || id == 0U || id > 9999U) { return 0U; }
    const uint32_t *old = mqtt_ip();
    if (port != mqtt_port() || id != mqtt_id() || ip[0] != old[0] || ip[1] != old[1] || ip[2] != old[2] || ip[3] != old[3]) {
        ++broker_settings;
    }
    if (port == 0U) { outbox_count = 0U; } /* no broker any more: nobody waits for these messages */
    mqtt_config(ip, port, id);
    reconfigured = 1U;
    reconfigured_at = hal_ms();
    return 1U;
}

uint32_t app_command(const uint32_t *data, uint32_t count) {
    static uint32_t text[TEXT_MAX];
    const uint32_t *name = data;
    uint32_t name_count = 0U, index = 0U, value = 0U, text_count = 0U, has_index = 0U, has_value = 0U;
    for (uint32_t i = 0U; i < count;) {
        uint32_t end = i;
        while (end < count && data[end] != '&') { ++end; }
        if (end - i >= 2U && data[i + 1U] == '=') {
            const uint32_t *field = &data[i + 2U];
            uint32_t length = end - i - 2U;
            if (data[i] == 'c') { name = field; name_count = length; }
            if (data[i] == 'i') { has_index = number(field, length, &index); if (has_index == 0U) { return 0U; } }
            if (data[i] == 'v') { has_value = number(field, length, &value); if (has_value == 0U) { return 0U; } }
            if (data[i] == 's') {
                text_count = 0U;
                for (uint32_t j = 0U; j < length; ++j) {
                    uint32_t c = field[j];
                    if (c == '+') { c = ' '; }
                    if (c == '%') {
                        if (j + 2U >= length || hex_digit(field[j + 1U]) == NONE || hex_digit(field[j + 2U]) == NONE) { return 0U; }
                        c = hex_digit(field[j + 1U]) * 16U + hex_digit(field[j + 2U]);
                        j += 2U;
                    }
                    if (text_count == TEXT_MAX) { return 0U; }
                    text[text_count++] = c;
                }
            }
        }
        i = end + 1U;
    }

    if (is(name, name_count, "all")) {
        stop_test();
        supervise(0U);
        for (uint32_t i = 0U; i < TEST_COUNT; ++i) { results[i].status = NOT_RUN; results[i].detail = ""; results[i].value = NONE; }
        pending = (1UL << TEST_COUNT) - 1U;
        return 1U;
    }
    if (is(name, name_count, "stop")) {
        if (current != NONE) {
            if (current == T_SUPERVISION) { supervise(0U); }
            results[current].status = NOT_RUN;
            results[current].detail = "Stopped";
        }
        stop_test();
        outputs_off();
        pending = 0U;
        return 1U;
    }
    if (is(name, name_count, "skip")) { skip_step = 1U; return current == T_SUPERVISION ? 1U : 2U; }
    if (is(name, name_count, "test") && has_index != 0U && index < TEST_COUNT) {
        /* LED, relay and buzzer tests would fight with supervision; its own test handles that itself. */
        if (index != T_SUPERVISION && (current == T_SUPERVISION ? was_supervising : supervising) != 0U) { return 2U; }
        if (index != current) { pending |= 1UL << index; }
        return 1U;
    }
    if (is(name, name_count, "verdict") && has_index != 0U && index == current && results[index].status == ASK) {
        results[index].status = value != 0U ? PASS : FAIL;
        results[index].detail = value != 0U ? "Confirmed by the tester" : "Rejected by the tester";
        stop_test();
        return 1U;
    }
    if (is(name, name_count, "vref") && value >= 1000U && value <= 3600U) {
        vref_mv = value;
        vref_set = 1U;
        adc_at = hal_ms() - 500U;
        return 1U;
    }
    if (is(name, name_count, "mqtt")) { return command_mqtt(text, text_count, value, has_index != 0U ? index : 1U); }
    if (current != NONE || pending != 0U) { return 2U; } /* manual control would disturb a running test */
    if (is(name, name_count, "monitor")) { supervise(value != 0U); return 1U; }
    if (is(name, name_count, "buzzer")) { set_buzzer(value != 0U); return 1U; }
    if (is(name, name_count, "led") && index < LED_COUNT) {
        if (supervising != 0U) { return 2U; }
        set_led(index, value != 0U);
        return 1U;
    }
    if (is(name, name_count, "relay")) {
        if (supervising != 0U) { return 2U; }
        set_relay(value != 0U);
        return 1U;
    }
    if (is(name, name_count, "charge") && hal_is_xip() == 0U) { charging = value != 0U; hal_charge(charging); return 1U; }
    if (is(name, name_count, "tx232") && text_count != 0U) {
        rx232_count = 0U;
        for (uint32_t i = 0U; i < text_count; ++i) { (void)hal_uart_tx(PORT_232, text[i]); }
        return 1U;
    }
    if (is(name, name_count, "tx485") && text_count != 0U && hal_is_xip() == 0U) {
        hal_485_send(text, text_count);
        rx485_count = hal_485_listen(rx485, TEXT_MAX, 500U);
        return 1U;
    }
    if (is(name, name_count, "at") && text_count != 0U) { at_send(text, text_count, 1000U); return 1U; }
    if (is(name, name_count, "ltepower")) {
        hal_lte_pwrkey(1U);
        pwrkey_until = (hal_ms() + 1000U) | 1U;
        return 1U;
    }
    return 0U;
}

/* ---- JSON ---- */
static void field(text_t *t, const char *name, uint32_t value) {
    (void)hal_ms(); /* also saves received LTE bytes: building the answer takes longer than the UART FIFO holds */
    text_str(t, ",\"");
    text_str(t, name);
    text_str(t, "\":");
    if (value == NONE) { text_str(t, "null"); } else { text_num(t, value); }
}
static void ip_text(text_t *t, const uint32_t *ip) {
    for (uint32_t i = 0U; i < 4U; ++i) {
        if (i != 0U) { text_char(t, '.'); }
        text_num(t, ip[i]);
    }
}

void app_summary_json(text_t *t) {
    text_str(t, "{\"ms\":");
    text_num(t, hal_ms());
    field(t, "vin", vin);
    field(t, "battery_mv", battery_mv);
    field(t, "relay", relay);
    field(t, "alarms", alarms);
    field(t, "line_faults", line_faults);
    text_str(t, ",\"inputs\":[");
    for (uint32_t i = 0U; i < 4U; ++i) {
        if (i != 0U) { text_char(t, ','); }
        text_num(t, inputs[i]);
    }
    text_str(t, "]}");
}

void app_state_json(text_t *t) {
    uint32_t second = NONE, now = hal_ms();
    (void)hal_rtc_seconds(&second);
    text_str(t, "{\"app\":\"gsafe-test\",\"ip\":\"");
    ip_text(t, net_info()->ip);
    text_str(t, "\",\"broker\":\"");
    ip_text(t, mqtt_ip());
    text_char(t, '"');
    field(t, "broker_port", mqtt_port());
    field(t, "mqtt", mqtt_connected());
    field(t, "id", mqtt_id());
    field(t, "ms", now);
    field(t, "boot", boot_id);
    field(t, "xip", hal_is_xip());
    field(t, "dhcp", net_info()->dhcp);
    field(t, "link", net_info()->link);
    field(t, "leds", leds);
    field(t, "buzzer", buzzer);
    field(t, "relay", relay);
    field(t, "vin", vin);
    field(t, "adc_ok", adc_ok);
    field(t, "raw", raw_battery);
    field(t, "t19", raw_t19);
    field(t, "mv", battery_mv);
    field(t, "percent", battery_percent());
    field(t, "vref", vref_mv);
    field(t, "vref_set", vref_set);
    field(t, "charge", charging);
    field(t, "chg_stat", hal_chg_stat());
    field(t, "chg_pg", hal_chg_pg());
    field(t, "rtc", second);
    field(t, "monitor", supervising);
    field(t, "alarms", alarms);
    field(t, "line_faults", line_faults);
    field(t, "power_alarm", power_alarm);
    field(t, "current", current);
    field(t, "pending", pending);
    field(t, "prompt_arg", prompt_arg);
    field(t, "at_busy", at_busy);
    field(t, "left", current == T_SUPERVISION && elapsed() < PERSON_MS ? (PERSON_MS - elapsed()) / 1000U : NONE);
    text_str(t, ",\"prompt\":\"");
    text_str(t, prompt);
    text_str(t, "\",\"inputs\":[");
    for (uint32_t i = 0U; i < 4U; ++i) {
        if (i != 0U) { text_char(t, ','); }
        text_num(t, inputs[i]);
    }
    text_str(t, "],\"tests\":[");
    for (uint32_t i = 0U; i < TEST_COUNT; ++i) {
        text_str(t, i != 0U ? ",{\"id\":\"" : "{\"id\":\"");
        text_str(t, test_ids[i]);
        text_char(t, '"');
        field(t, "status", results[i].status);
        field(t, "value", results[i].value);
        field(t, "ms", results[i].ms);
        text_str(t, ",\"detail\":\"");
        text_str(t, results[i].detail);
        text_str(t, "\"}");
    }
    text_str(t, "],\"events\":[");
    uint32_t shown = event_count < EVENTS ? event_count : EVENTS;
    for (uint32_t i = 0U; i < shown; ++i) {
        const event_t *e = &events[(event_count - 1U - i) % EVENTS]; /* newest first */
        text_str(t, i != 0U ? ",[" : "[");
        text_num(t, e->number); text_char(t, ',');
        text_num(t, e->ms); text_char(t, ',');
        text_num(t, e->code); text_char(t, ',');
        text_num(t, e->arg); text_char(t, ']');
    }
    text_str(t, "],\"undelivered\":["); /* event numbers of alarms that the broker did not confirm in time */
    for (uint32_t i = 0U, comma = 0U; i < OUTBOX && i < outbox_count; ++i) {
        if (outbox[i].state == DELIVERED || now - outbox[i].ms <= DELIVERY_MS) { continue; }
        if (comma != 0U) { text_char(t, ','); }
        text_num(t, outbox[i].number);
        comma = 1U;
    }
    text_str(t, "],\"rx232\":");
    text_json(t, rx232, rx232_count);
    text_str(t, ",\"rx485\":");
    text_json(t, rx485, rx485_count);
    text_str(t, ",\"at\":");
    text_json(t, reply, reply_count);
    text_char(t, '}');
}

/* ---- */
void app_init(void) {
    for (uint32_t i = 0U; i < TEST_COUNT; ++i) { results[i].detail = ""; results[i].value = NONE; }
    prompt_arg = NONE;
    boot_id = hal_boot_id() & 0x7FFFFFFFU;
    if (hal_rtc_start() == 0U) { printf("[FAIL] RTC start\n"); }
    vin = hal_vin_ok();
    hal_input_select(0U);
    channel_at = hal_ms();
    adc_at = hal_ms() - 500U;
    event(EV_START, 0U);
}

void app_poll(void) {
    uint32_t now = hal_ms(), byte = 0U;
    scan_inputs(now);
    check_lines(now);
    scan_power(now);
    check_passes(now);
    if (buzzer_until != 0U && (int32_t)(now - buzzer_until) >= 0) { set_buzzer(0U); }
    if (pwrkey_until != 0U && (int32_t)(now - pwrkey_until) >= 0) {
        pwrkey_until = 0U;
        hal_lte_pwrkey(0U);
    }
    outbox_poll(now);
    at_poll();
    if (current == NONE || current == T_SUPERVISION) {
        while (hal_uart_rx(PORT_232, &byte) != 0U) {
            if (rx232_count == TEXT_MAX) { rx232_count = 0U; }
            rx232[rx232_count++] = byte;
        }
    }
    if (supervising != 0U) { show_supervision(now); }
    run_tests();
}
