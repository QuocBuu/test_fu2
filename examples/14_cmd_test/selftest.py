#!/usr/bin/env python3
"""Tests of the one-key firmware on simulated boards, about 30 s:  python3 selftest.py"""
import json
import os
import pathlib
import pty
import re
import socket
import subprocess
import sys
import threading
import time
import traceback
import urllib.request
from concurrent.futures import ThreadPoolExecutor

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent))
from uart import HERE, build_sim  # noqa: E402

PORTS = iter(range(8110, 8200, 2))


class Board:
    def __init__(self, **environment):
        self.port = next(p for p in PORTS if all(socket.socket().connect_ex(("127.0.0.1", q)) for q in (p, p + 1)))
        self.process = subprocess.Popen([PROGRAM, str(self.port), str(self.port + 1)], stdin=subprocess.PIPE, bufsize=0,
                                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env={**os.environ, **environment})
        self.text, self.seen = "", 0
        threading.Thread(target=self.read, daemon=True).start()
        self.expect("SPACE  stop")

    def read(self):
        while data := self.process.stdout.read(4096):
            self.text += data.decode()

    def expect(self, pattern, seconds=8):
        end = time.time() + seconds
        while time.time() < end:
            if found := re.search(pattern, self.text[self.seen:]):
                self.seen += found.end()
                return found
            time.sleep(0.02)
        raise AssertionError(f"timeout: {pattern!r}; got: {self.text[self.seen:]!r}")

    def key(self, keys, pattern=None, seconds=8):
        self.process.stdin.write(keys.encode())
        return self.expect(pattern, seconds) if pattern else None

    def set(self, **knobs):
        query = "&".join(f"{k}={v}" for k, v in knobs.items())
        return json.load(urllib.request.urlopen(f"http://127.0.0.1:{self.port + 1}/set?{query}", timeout=5))

    def outputs(self):
        return self.set()


def touch_inputs(b):
    b.expect("IN1 open")
    for i in range(1, 5):
        b.set(**{f"in{i}": 3})
        b.expect(f"IN{i} SHORTED")
        b.set(**{f"in{i}": 0})
        b.expect(rf"IN{i} open \(ok\)" if i < 4 else r"\[PASS\] Inputs")


def full_run():
    b = Board()
    b.key("a")
    for name in ("24 V input", "EEPROM", "RTC", "Charger", "RS-232", "RS-485", "Ethernet"):
        b.expect(re.escape(f"[PASS] {name}"), 10)
    b.key("y", r"\[PASS\] LEDs")
    b.expect("3 times"); b.key("y", r"\[PASS\] Buzzer")
    b.expect("with D14"); b.key("y", r"\[PASS\] Relay")
    touch_inputs(b)
    b.expect("multimeter\\?"); b.key("y", r"\[PASS\] Battery ADC.*= 38[45]\d")
    b.expect(r"\[PASS\] LTE 4G.*= 23", 20)
    b.expect("BOARD PASS: 13 pass, 0 fail, 0 skipped")


def failures():
    b = Board()
    b.set(vin=0); b.key("p", r"\[FAIL\] 24 V"); b.key("c", r"\[FAIL\] Charger: CHG_PG")
    b.set(vin=1, charger=0); b.key("c", r"\[FAIL\] Charger: enabled")
    b.set(mv=4180); b.key("c", r"\[SKIP\] Charger")
    b.set(eeprom=2); b.key("m", r"\[FAIL\] EEPROM: U15 answers")
    b.set(eeprom=0); b.key("m", r"\[FAIL\] EEPROM: no answer")
    b.set(loop232=0); b.key("2", r"\[FAIL\] RS-232.*= 0")
    b.set(echo485=0); b.key("4", r"\[FAIL\] RS-485")
    b.set(rtc=0); b.key("t", r"\[FAIL\] RTC: RTC stopped", 12)
    b.set(rtc=2); b.key("t", r"\[FAIL\] RTC: 3 RTC seconds")
    b.set(link=0); b.key("e", r"\[FAIL\] Ethernet: W5500 works, but no link")
    b.set(link=1, w5500=0); b.key("e", r"\[FAIL\] Ethernet: no answer")
    b.key("s", "BOARD FAIL: 0 pass, 6 fail, 7 skipped")


def ping_and_modem():
    b = Board()
    b.set(dhcp=0); b.key("e", "Does the ping", 10); b.key("n", r"\[FAIL\] Ethernet")
    b.key("e", "Does the ping", 10); b.key("y", r"\[PASS\] Ethernet")
    b.set(sim=0); b.key("g", r"\[FAIL\] LTE 4G: modem works, but no SIM", 20)
    b.set(sim=1, net=0); b.key("g", "SIM ready"); b.key(" ", r"\[STOP\] LTE")
    b.key("s", "g  LTE 4G +-- not run")


def modem_dead():
    b = Board()
    b.set(modem=0); b.key("g", r"\[FAIL\] LTE 4G: modem does not answer", 30)


def battery():
    b = Board()
    b.set(battery=0); b.key("v", r"\[FAIL\] Battery ADC: battery low or not fitted")
    b.set(battery=1); b.key("v", "Charging off"); b.key("y")  # too early, must not count
    b.expect("multimeter\\?"); b.key("-", "VREFP 3290"); b.key("+", "VREFP 3300"); b.key("n", r"\[FAIL\] Battery ADC")
    b.set(mv=4400, vref=3500); b.key("v", "multimeter\\?"); b.set(vref=3000); time.sleep(0.5)
    b.key("y", "More than 4300"); b.key(" ", r"\[STOP\] Battery")
    b.set(adc=0); b.key("v", r"\[FAIL\] Battery ADC: ADC gives no result")


def inputs():
    b = Board()
    b.key("i", "IN1 open"); b.set(in1=3, in2=3); b.expect(r"\[FAIL\] Inputs: inputs connected together.*= 2")
    b.set(in1=0, in2=0, iso=0); b.key("i", r"\[FAIL\] Inputs: all inputs read shorted")
    b.set(iso=1, in3=3); b.key("i", "IN3 SHORTED"); b.set(in3=0); b.expect(r"IN3 open  "); b.key("n", r"\[FAIL\] Inputs")
    b.set(in4=2); b.key("i", "IN4 resistor"); b.set(in4=1); b.expect("IN4 FAULT"); b.set(in4=0)
    b.expect("IN4 open"); b.key("x")
    touch_inputs_after(b)


def touch_inputs_after(b):
    for i in range(1, 5):
        b.set(**{f"in{i}": 3}); b.expect(f"IN{i} SHORTED"); b.set(**{f"in{i}": 2})
        b.expect(rf"IN{i} resistor \(ok\)" if i < 4 else r"\[PASS\] Inputs")


def keys_and_outputs():
    b = Board()
    b.key("R", "--- Relay"); time.sleep(0.1)
    assert b.outputs()["relay"] == 1
    b.key("b", r"\[STOP\] Relay"); b.expect("--- Buzzer"); time.sleep(0.05)
    state = b.outputs()
    assert state["relay"] == 0 and state["buzzer"] == 1, state
    b.key("\r\nq", "3 times"); b.key("n", r"\[FAIL\] Buzzer")
    b.key("l", "All 7"); seen = set()
    for _ in range(60):
        seen.add(b.outputs()["leds"]); time.sleep(0.05)
    assert seen >= {1 << i for i in range(7)} | {127}, seen
    b.key("y", r"\[PASS\] LEDs"); state = b.outputs()
    assert state["leds"] == state["buzzer"] == state["relay"] == 0, state
    b.key("?", "Press one key"); b.key("y n+-", None); b.key("s", "BOARD FAIL: 1 pass, 1 fail, 11")
    b.key("a", r"\[PASS\] EEPROM"); b.key(" ", r"\[STOP\] RTC"); b.expect("--- Charger")
    b.key("m", r"\[STOP\] Charger"); b.expect(r"\[PASS\] EEPROM"); b.key("s", "NOT COMPLETE: 2 pass, 0 fail, 11")


def xip():
    b = Board(SIM_XIP="1")
    for key in "4cv":
        b.key(key, r"\[SKIP\]")
    b.set(vin=0); b.key("p", r"\[SKIP\]"); b.key("v", "multimeter\\?"); b.key("y", r"\[PASS\] Battery")


def console():
    """The PC console sends a key without Enter and restores the terminal."""
    master, slave = pty.openpty()
    process = subprocess.Popen([sys.executable, HERE / "uart.py", "--sim"], stdin=slave, stdout=slave, stderr=slave)
    text, end = "", time.time() + 30
    def until(what):
        nonlocal text
        while what not in text:
            assert time.time() < end, text
            text += os.read(master, 4096).decode()
        text = text.split(what, 1)[1]
    until("SPACE  stop"); os.write(master, b"m"); until("[PASS] EEPROM")
    process.send_signal(2)
    assert process.wait(5) == 0


def serial_link():
    """uart.py on a serial port: menu request, single key, unplug, reconnect, log."""
    link = f"/tmp/gsafe_uart_{os.getpid()}"
    screen, slave = pty.openpty()
    board, port = pty.openpty()
    os.symlink(os.ttyname(port), link)
    process = subprocess.Popen([sys.executable, HERE / "uart.py", link], stdin=slave, stdout=slave, stderr=slave)
    try:
        assert os.read(board, 1) == b"h"
        os.write(screen, b"m")
        assert os.read(board, 1) == b"m"
        os.write(board, b"[PASS] EEPROM\r\n")
        os.unlink(link)
        os.close(port); os.close(board)
        time.sleep(1)
        board, port = pty.openpty()
        os.symlink(os.ttyname(port), link)
        assert os.read(board, 1) == b"h"
        process.send_signal(2)
        assert process.wait(5) == 0
        text = os.read(screen, 4096).decode()
        assert "[PASS] EEPROM" in text and "waiting for it" in text, text
        log = pathlib.Path(re.search(r"log: (\S+)", text)[1])
        assert "[PASS] EEPROM" in log.read_text()
        log.unlink()
    finally:
        process.kill()
        os.unlink(link)


def check(test):
    try:
        test()
        return f"[PASS] {test.__name__}"
    except Exception:
        return f"[FAIL] {test.__name__}\n{traceback.format_exc()}"


BOARDS = []
PROGRAM = build_sim()
start = Board.__init__
Board.__init__ = lambda self, **e: (BOARDS.append(self), start(self, **e))[1]
try:
    with ThreadPoolExecutor(4) as pool:
        lines = list(pool.map(check, [full_run, failures, modem_dead, ping_and_modem, battery, inputs, keys_and_outputs, xip, console, serial_link]))
finally:
    for board in BOARDS:
        board.process.terminate()
print("\n".join(lines))
sys.exit(any("[FAIL]" in line for line in lines))
