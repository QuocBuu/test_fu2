/**
 * @file hal_sim.c
 * @brief hal.h on a PC: simulated board modules and a register-level W5500 on Linux sockets.
 *
 * Usage: gsafe_sim [web port, default 8080] [control port, default web port + 1]
 * The control port changes the simulated board, like a person at the bench (see /set in control()).
 * Environment: SIM_BIND (default 127.0.0.1), SIM_NO_DHCP=1, SIM_XIP=1, SIM_LEASE=<DHCP lease in seconds>.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "hal.h"
#include "control_page.h"

/* ---- simulated board ---- */
static struct { const char *name; uint32_t value; } knobs[] = {
    {"in1", 0}, {"in2", 0}, {"in3", 0}, {"in4", 0}, {"vin", 1}, {"mv", 3850}, {"vref", 3300}, {"eeprom", 1}, {"rtc", 1},
    {"loop232", 1}, {"echo485", 1}, {"modem", 1}, {"sim", 1}, {"net", 1}, {"w5500", 1}, {"link", 1}, {"iso", 1}, {"charger", 1}, {"adc", 1},
    {"battery", 1}, {"dhcp", 1}}; /* dhcp: 0 silent, 2 refuses every request */
enum { K_IN1, K_IN2, K_IN3, K_IN4, K_VIN, K_MV, K_VREF, K_EEPROM, K_RTC, K_232, K_485, K_MODEM, K_SIM, K_NET, K_W5500,
       K_LINK, K_ISO, K_CHARGER, K_ADC, K_BATTERY, K_DHCP, KNOBS };
#define KNOB(k) (knobs[k].value)

static uint32_t leds, buzzer, relay, input_channel, charge = 1, pwrkey, eeprom[32768];
static uint32_t modem_on_at, rtc_epoch;
static uint32_t fifo[2][4096], fifo_head[2], fifo_tail[2], tx485[256], tx485_count;
static char at_line[256];
static uint32_t at_length;
static int listener = -1, controller = -1, web_port = 8080;
static const char *bind_address = "127.0.0.1";
static void w5500_step(void);

uint32_t hal_ms(void) {
    static struct timespec zero;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (zero.tv_sec == 0) { zero = now; }
    return (uint32_t)((now.tv_sec - zero.tv_sec) * 1000 + (now.tv_nsec - zero.tv_nsec) / 1000000);
}
void hal_wait_ms(uint32_t ms) { usleep(ms * 1000); }
uint32_t hal_boot_id(void) { return (uint32_t)time(NULL) * 1000003u ^ (uint32_t)getpid() * 7919u; }
uint32_t hal_is_xip(void) { return getenv("SIM_XIP") != NULL; }
void hal_led(uint32_t i, uint32_t on) { leds = on ? leds | 1u << i : leds & ~(1u << i); }
void hal_buzzer(uint32_t on) { buzzer = on; }
void hal_relay(uint32_t on) { relay = on; }
void hal_input_select(uint32_t c) { input_channel = c; }
uint32_t hal_input_read(void) { return KNOB(K_ISO) ? KNOB(K_IN1 + input_channel) : 3; }
uint32_t hal_vin_ok(void) { return KNOB(K_VIN) != 0; }
/* Without a battery the charger holds VBAT near 4.2 V; charging off, C47 and the divider discharge it. */
static uint32_t battery_mv(void) {
    static double empty = 4200;
    static uint32_t last;
    uint32_t now = hal_ms();
    for (; last != now; ++last) { empty = charge && KNOB(K_VIN) ? 4200 : empty * (1 - 1 / 1900.0); }
    return KNOB(K_BATTERY) ? KNOB(K_MV) : (uint32_t)empty;
}
uint32_t hal_adc(uint32_t channel, uint32_t *raw) {
    uint32_t value = channel == 0 ? battery_mv() * 4095 / 4 / KNOB(K_VREF) : 1234;
    *raw = value > 4095 ? 4095 : value;
    return KNOB(K_ADC);
}
void hal_charge(uint32_t enable) { charge = enable; }
uint32_t hal_chg_pg(void) { return !KNOB(K_VIN); }
uint32_t hal_chg_stat(void) { return !(charge && KNOB(K_VIN) && KNOB(K_CHARGER) && battery_mv() < 4150); }
uint32_t hal_eeprom_read(uint32_t a, uint32_t *d, uint32_t n) { memcpy(d, &eeprom[a], n * 4); return KNOB(K_EEPROM) != 0; }
uint32_t hal_eeprom_write(uint32_t a, const uint32_t *d, uint32_t n) {
    if (KNOB(K_EEPROM) == 1) { memcpy(&eeprom[a], d, n * 4); } /* 2 = write protected */
    usleep(6000);
    return KNOB(K_EEPROM) != 0;
}
uint32_t hal_rtc_start(void) { rtc_epoch = hal_ms(); return 1; }
uint32_t hal_rtc_seconds(uint32_t *s) { 
    static uint32_t shown; /* 0 = stopped: keeps the last time */
    if (KNOB(K_RTC)) { shown = (hal_ms() - rtc_epoch) / (KNOB(K_RTC) == 2 ? 900 : 1000); }
    *s = shown;
    return 1;
}
void hal_lte_pwrkey(uint32_t on) {
    if (pwrkey && !on && KNOB(K_MODEM) && modem_on_at == 0) { modem_on_at = hal_ms() + 1500; }
    pwrkey = on;
}
static void push(uint32_t port, const char *s) {
    for (; *s; ++s) { fifo[port][fifo_head[port]++ % 4096] = (unsigned char)*s; }
}
static void modem(void) {
    at_line[at_length] = 0;
    if (!KNOB(K_MODEM) || modem_on_at == 0 || hal_ms() < modem_on_at) { return; }
    if (!strcmp(at_line, "AT") || !strcmp(at_line, "ATE0")) { push(PORT_LTE, "\r\nOK\r\n"); }
    else if (!strcmp(at_line, "ATI")) { push(PORT_LTE, "\r\nNEOWAY\r\nN723 (simulated)\r\n\r\nOK\r\n"); }
    else if (!strcmp(at_line, "AT+CPIN?")) { push(PORT_LTE, KNOB(K_SIM) ? "\r\n+CPIN: READY\r\n\r\nOK\r\n" : "\r\n+CME ERROR: 10\r\n"); }
    else if (!strcmp(at_line, "AT+CSQ")) { push(PORT_LTE, "\r\n+CSQ: 23,99\r\n\r\nOK\r\n"); }
    else if (!strcmp(at_line, "AT+CREG?")) { push(PORT_LTE, "\r\n+CREG: 0,2\r\n\r\nOK\r\n"); }
    else if (!strcmp(at_line, "AT+CEREG?")) { push(PORT_LTE, KNOB(K_NET) ? "\r\n+CEREG: 0,1\r\n\r\nOK\r\n" : "\r\n+CEREG: 0,2\r\n\r\nOK\r\n"); }
    else if (!strcmp(at_line, "AT$BIN")) { for (int i = 0; i < 300; ++i) { push(PORT_LTE, "\1"); } push(PORT_LTE, "\r\nOK\r\n"); }
    else { push(PORT_LTE, "\r\nERROR\r\n"); }
}
uint32_t hal_uart_tx(uint32_t port, uint32_t byte) {
    if (port == PORT_232) {
        if (KNOB(K_232)) { fifo[0][fifo_head[0]++ % 4096] = byte; }
    } else if (byte == '\r') { modem(); at_length = 0; }
    else if (at_length < 255) { at_line[at_length++] = (char)byte; }
    return 1;
}
uint32_t hal_uart_rx(uint32_t port, uint32_t *byte) {
    if (fifo_tail[port] == fifo_head[port]) { return 0; }
    *byte = fifo[port][fifo_tail[port]++ % 4096];
    return 1;
}
void hal_485_send(const uint32_t *data, uint32_t count) {
    tx485_count = count < 256 ? count : 256;
    memcpy(tx485, data, tx485_count * 4);
    usleep(count * 1042 + 3000);
}
uint32_t hal_485_listen(uint32_t *data, uint32_t count, uint32_t ms) {
    uint32_t n = !KNOB(K_485) ? 0 : tx485_count < count ? tx485_count : count;
    memcpy(data, tx485, n * 4);
    usleep(n == count ? n * 1042 : ms * 1000);
    return n;
}

/* ---- W5500: registers, 2 KB buffers, commands ---- */
static uint8_t common[256], regs[8][256], txbuf[8][2048], rxbuf[8][2048];
static uint32_t rx_write[8];
static int fds[8], connecting[8], closing[8];
#define R16(s, a) ((uint32_t)(regs[s][a] << 8 | regs[s][(a) + 1]))
#define W16(s, a, v) (regs[s][a] = (uint8_t)((v) >> 8), regs[s][(a) + 1] = (uint8_t)(v))

static int listen_on(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    inet_pton(AF_INET, bind_address, &address.sin_addr);
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (bind(fd, (struct sockaddr *)&address, sizeof address) || listen(fd, 16)) { perror("bind"); exit(1); }
    fcntl(fd, F_SETFL, O_NONBLOCK);
    return fd;
}

static void socket_closed(uint32_t s) {
    if (fds[s] >= 0) { close(fds[s]); }
    fds[s] = -1;
    connecting[s] = closing[s] = 0;
    regs[s][3] = 0;
}

static void rx_put(uint32_t s, const uint8_t *data, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) { rxbuf[s][rx_write[s]++ & 2047] = data[i]; }
}

/* A tiny DHCP server: answers DISCOVER with OFFER and REQUEST with ACK for 10.0.0.77. */
static void dhcp_answer(uint32_t s, const uint8_t *q, uint32_t n) {
    uint8_t a[300] = {0}, head[8] = {10, 0, 0, 1, 0, 67, 1, 44};
    uint32_t type = 0;
    if (getenv("SIM_NO_DHCP") || n < 244 || !KNOB(K_LINK) || !KNOB(K_DHCP)) { return; }
    for (uint32_t i = 240; i + 1 < n && q[i] != 255; i += 2u + q[i + 1]) { if (q[i] == 53) { type = q[i + 2]; } }
    uint32_t lease = getenv("SIM_LEASE") ? (uint32_t)atoi(getenv("SIM_LEASE")) : 3600;
    memcpy(a, q, 236);
    a[0] = 2; a[16] = 10; a[19] = 77;
    const uint8_t options[] = {99, 130, 83, 99, 53, 1, type == 1 ? 2 : KNOB(K_DHCP) == 2 ? 6 : 5, 1, 4, 255, 255, 255, 0, 3, 4, 10, 0, 0, 1,
                               54, 4, 10, 0, 0, 1, 51, 4, 0, 0, (uint8_t)(lease >> 8), (uint8_t)lease, 255};
    memcpy(a + 236, options, sizeof options);
    rx_put(s, head, 8);
    rx_put(s, a, 300);
}

static void command(uint32_t s, uint32_t c) {
    if (c == 0x01) {
        socket_closed(s);
        rx_write[s] = 0;
        W16(s, 0x22, 0); W16(s, 0x24, 0); W16(s, 0x28, 0);
        regs[s][3] = (regs[s][0] & 15) == 2 ? 0x22 : 0x13;
    } else if (c == 0x02 && regs[s][3] == 0x13) { regs[s][3] = 0x14; }
    else if (c == 0x04 && regs[s][3] == 0x13) {
        struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons((uint16_t)R16(s, 0x10))};
        memcpy(&to.sin_addr, &regs[s][0x0C], 4);
        fds[s] = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
        connecting[s] = 1;
        regs[s][3] = 0x15;
        if (connect(fds[s], (struct sockaddr *)&to, sizeof to) && errno != EINPROGRESS) { socket_closed(s); }
    } else if (c == 0x08 && fds[s] >= 0) {
        closing[s] = 1;
        regs[s][3] = 0x18;
    } else if (c == 0x10) { socket_closed(s); }
    else if (c == 0x20 && regs[s][3] == 0x22) {
        uint8_t data[2048];
        uint32_t read = R16(s, 0x22), n = (R16(s, 0x24) - read) & 0xFFFF;
        for (uint32_t i = 0; i < n && i < 2048; ++i) { data[i] = txbuf[s][(read + i) & 2047]; }
        W16(s, 0x22, R16(s, 0x24));
        if (R16(s, 0x10) == 67) { dhcp_answer(s, data, n); }
    }
}

static uint32_t rx_size(uint32_t s) { return (rx_write[s] - R16(s, 0x28)) & 0xFFFF; }

static void w5500_step(void) {
    for (uint32_t s = 0; s < 8; ++s) {
        if (regs[s][3] == 0x14 && KNOB(K_LINK)) {
            int fd = accept(listener, NULL, NULL);
            if (fd >= 0) { fcntl(fd, F_SETFL, O_NONBLOCK); fds[s] = fd; regs[s][3] = 0x17; }
        }
        if (fds[s] < 0) { continue; }
        if (connecting[s]) {
            struct pollfd p = {fds[s], POLLOUT, 0};
            int error = 0;
            socklen_t size = sizeof error;
            if (poll(&p, 1, 0) <= 0) { continue; }
            getsockopt(fds[s], SOL_SOCKET, SO_ERROR, &error, &size);
            if (error) { socket_closed(s); continue; }
            connecting[s] = 0;
            regs[s][3] = 0x17;
        }
        for (uint32_t read = R16(s, 0x22), end = R16(s, 0x24); read != end;) { /* data the firmware released with SEND */
            ssize_t n = send(fds[s], &txbuf[s][read & 2047], 1, MSG_NOSIGNAL);
            if (n <= 0) { if (errno != EAGAIN) { socket_closed(s); } break; }
            read = (read + 1) & 0xFFFF;
            W16(s, 0x22, read);
        }
        if (fds[s] < 0) { continue; }
        if (closing[s] == 1 && R16(s, 0x22) == R16(s, 0x24)) { shutdown(fds[s], SHUT_WR); closing[s] = 2; }
        uint8_t data[2048];
        uint32_t room = 2048 - rx_size(s);
        if (closing[s]) { room = 2048; }
        if (room == 0 || regs[s][3] == 0x1C) { continue; }
        ssize_t n = recv(fds[s], data, room, 0);
        if (n > 0 && !closing[s]) { rx_put(s, data, (uint32_t)n); }
        if (n == 0) { if (closing[s]) { socket_closed(s); } else { regs[s][3] = 0x1C; } }
        if (n < 0 && errno != EAGAIN) { socket_closed(s); }
    }
}

static void control(void);

void hal_eth_reset(uint32_t active) {
    if (active) { for (uint32_t s = 0; s < 8; ++s) { socket_closed(s); } }
}

void hal_w5500(uint32_t address, uint32_t ctrl, uint32_t *data, uint32_t count) {
    uint32_t block = ctrl >> 3, s = block / 4, write = ctrl & 4;
    if (!KNOB(K_W5500)) { for (uint32_t i = 0; i < count; ++i) { data[i] = 0; } return; }
    w5500_step();
    common[0x39] = 4;
    common[0x2E] = KNOB(K_LINK) ? 0xBF : 0xBE;
    for (uint32_t i = 0; i < count; ++i, ++address) {
        if (block == 0) {
            if (write) { common[address & 255] = (uint8_t)data[i]; } else { data[i] = common[address & 255]; }
        } else if (block % 4 == 1) {
            uint32_t a = address & 255;
            W16(s, 0x20, 2048 - ((R16(s, 0x24) - R16(s, 0x22)) & 0xFFFF));
            W16(s, 0x26, rx_size(s));
            if (!write) { data[i] = regs[s][a]; }
            else if (a == 1) { command(s, data[i]); } /* the command register clears itself */
            else if (a != 3) { regs[s][a] = (uint8_t)data[i]; }
        } else {
            uint8_t *cell = &(block % 4 == 2 ? txbuf : rxbuf)[s][address & 2047];
            if (write) { *cell = (uint8_t)data[i]; } else { data[i] = *cell; }
        }
    }
    control();
}

/* ---- control port: GET /set?in1=3&vin=0, GET /outputs, GET / ---- */
static void control(void) {
    static uint32_t last;
    if (hal_ms() == last) { usleep(20); return; }
    last = hal_ms();
    int fd = accept(controller, NULL, NULL);
    if (fd < 0) { return; }
    char request[1024] = {0}, body[1024];
    struct timeval timeout = {0, 100000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    if (recv(fd, request, sizeof request - 1, 0) > 0) {
        char *end = strstr(request, " HTTP"), *query = strstr(request, "/set?");
        if (end) { *end = 0; }
        for (char *item = query ? strtok(query + 5, "&") : NULL; item; item = strtok(NULL, "&")) {
            char *equal = strchr(item, '=');
            if (!equal) { continue; }
            *equal = 0;
            for (uint32_t k = 0; k < KNOBS; ++k) { if (!strcmp(item, knobs[k].name)) { KNOB(k) = (uint32_t)atoi(equal + 1); } }
        }
        int page = !strncmp(request, "GET / ", 6) || !strcmp(request, "GET /");
        int n = snprintf(body, sizeof body, "{\"leds\":%u,\"buzzer\":%u,\"relay\":%u", leds, buzzer, relay);
        for (uint32_t k = 0; k < KNOBS; ++k) { n += snprintf(body + n, sizeof body - (size_t)n, ",\"%s\":%u", knobs[k].name, KNOB(k)); }
        n += snprintf(body + n, sizeof body - (size_t)n, "}");
        dprintf(fd, "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nConnection: close\r\nContent-Length: %d\r\n\r\n",
                page ? "text/html; charset=utf-8" : "application/json", page ? (int)sizeof control_page - 1 : n);
        if (write(fd, page ? control_page : body, page ? sizeof control_page - 1 : (size_t)n) < 0) { perror("control"); }
    }
    close(fd);
}

static int arguments_count;
static char **arguments;
__attribute__((constructor)) static void keep_arguments(int argc, char **argv) { arguments_count = argc; arguments = argv; }

void hal_init(void) {
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (getenv("SIM_BIND")) { bind_address = getenv("SIM_BIND"); }
    if (arguments_count > 1) { web_port = atoi(arguments[1]); }
    int control_port = arguments_count > 2 ? atoi(arguments[2]) : web_port + 1;
    for (uint32_t s = 0; s < 8; ++s) { fds[s] = -1; }
    for (uint32_t i = 0; i < 32768; ++i) { eeprom[i] = 0xFF; }
    listener = listen_on(web_port);
    controller = listen_on(control_port);
    printf("SIMULATION  web http://%s:%d/   bench http://%s:%d/\n", bind_address, web_port, bind_address, control_port);
}
