#!/usr/bin/env python3
"""Tests of the test app itself, on simulated boards (about one minute):  python3 selftest.py
Only the web server part, on a real board:                               python3 selftest.py --board <IP>"""
import asyncio
import http.client
import json
import os
import random
import signal
import socket
import subprocess
import sys
import threading
import time
import traceback
from concurrent.futures import ThreadPoolExecutor

from server import HERE, OUT, Broker

NAMES = "eth mqtt power battery charger eeprom rtc rs232 rs485 lte led buzzer relay supervision".split()
NOT_RUN, RUNNING, PASS, FAIL, SKIP, ASK = range(6)
BUSY = threading.Lock()
LINK_LOST, LINK_BACK, BROKER_LOST, BROKER_BACK, LATE, LINE_CUT, LINE_FAULT, LINE_OK = range(8, 16)  # event codes


class Board:
    def __init__(self, address, port, bench=None):
        self.address, self.port, self.bench = address, port, bench

    def ask(self, method, path, body=None, port=None):
        link = http.client.HTTPConnection(self.address, port or self.port, timeout=8)
        try:
            link.request(method, path, body)
            answer = link.getresponse()
            return answer.status, answer.read()
        finally:
            link.close()

    def short(self, i):
        """Wait until IN<i> is asked for, short it, and wait for the request to remove the wire."""
        self.wait(f"ask short IN{i}", lambda s: "Connect to" in s["prompt"] and s["prompt_arg"] == i, 60)
        self.set(**{f"in{i}": 3})
        self.wait(f"ask open IN{i}", lambda s: "Remove the wire" in s["prompt"] and s["prompt_arg"] == i)

    def state(self):
        return json.loads(self.ask("GET", "/api/state")[1])

    def cmd(self, text, expect=200):
        status = self.ask("POST", "/api/cmd", text)[0]
        assert status == expect, f"{text}: HTTP {status}, expected {expect}"

    def set(self, **knobs):
        self.ask("GET", "/set?" + "&".join(f"{k}={v}" for k, v in knobs.items()), port=self.bench)

    def outputs(self):
        return json.loads(self.ask("GET", "/outputs", port=self.bench)[1])

    def wait(self, what, check, seconds=10):
        end = time.time() + seconds
        while time.time() < end:
            state = self.state()
            if check(state):
                return state
            time.sleep(0.1)
        raise AssertionError(f"timeout: {what}: " + json.dumps(state, ensure_ascii=False)[:900])

    def test(self, name):
        return self.state()["tests"][NAMES.index(name)]

    def connections(self):
        """Lost and restored connections in the event log, oldest first."""
        return [e[2] for e in reversed(self.state()["events"]) if LINK_LOST <= e[2] <= BROKER_BACK]

    def becomes(self, name, status, seconds=5):
        i = NAMES.index(name)
        return self.wait(f"{name} becomes {status}", lambda s: s["tests"][i]["status"] == status, seconds)["tests"][i]

    def result(self, name, status, seconds=40, start=True):
        i = NAMES.index(name)
        if start:
            self.cmd(f"c=test&i={i}")
        state = self.wait(f"{name} finished", lambda s: not s["pending"] >> i & 1 and s["tests"][i]["status"] not in (NOT_RUN, RUNNING), seconds)
        got = state["tests"][i]
        assert got["status"] == status, f"{name}: {got}"
        return got


def free_ports(taken=set()):
    """An even port p with p and p + 1 free, never given twice."""
    with BUSY:
        while True:
            base = random.randrange(20000, 32000, 2)  # below the range the system uses for clients
            with socket.socket() as one, socket.socket() as two:
                try:
                    one.bind(("127.0.0.1", base))
                    two.bind(("127.0.0.1", base + 1))
                except OSError:
                    continue
            if base not in taken:
                taken.add(base)
                return base


class Simulation(Board):
    def __init__(self, **environment):
        base = free_ports()
        super().__init__("127.0.0.1", base, base + 1)
        self.log = open(OUT / f"selftest_{base}.log", "w+")
        self.process = subprocess.Popen([OUT / "gsafe_sim", str(base)], stdout=self.log, stderr=self.log,
                                        env={**os.environ, **environment})

    def __enter__(self):
        for _ in range(150):
            try:
                self.state()
                return self
            except OSError:
                time.sleep(0.1)
        raise AssertionError("simulation did not start")

    def __exit__(self, *_):
        alive = self.process.poll() is None
        self.process.terminate()
        self.process.wait()
        self.log.seek(0)
        text = self.log.read()
        self.log.close()
        os.unlink(self.log.name)
        assert alive and "ERROR" not in text and "runtime error" not in text, "simulation crashed:\n" + text[-3000:]


class LocalBroker:
    """The broker of server.py in a thread; close() cuts every client, silent=True loses all messages."""

    def __init__(self, port=0):
        self.messages, self.loop = [], asyncio.new_event_loop()
        self.broker = Broker(lambda topic, payload: self.messages.append((topic, payload.decode())))
        ready = threading.Event()

        async def start():
            self.server = await asyncio.start_server(self.broker.client, "127.0.0.1", port)
            self.port = self.server.sockets[0].getsockname()[1]
            ready.set()

        def run():
            self.loop.run_until_complete(start())
            self.loop.run_forever()
        threading.Thread(target=run, daemon=True).start()
        assert ready.wait(5), "broker did not start"

    def close(self):
        def stop():
            self.server.close()
            for writer in list(self.broker.clients):
                writer.close()
        self.loop.call_soon_threadsafe(stop)
        time.sleep(0.3)

    def connect(self, board, number=1):
        board.cmd(f"c=mqtt&i={number}&v={self.port}&s=127.0.0.1")
        board.wait("MQTT connected", lambda s: s["mqtt"] == 1)


def follow_supervision(board, xip=False):
    """Do what the page asks, like a person at the bench, and check the outputs."""
    for i in range(1, 5):
        board.short(i)
        assert board.outputs()["relay"] == 1, "relay must be on during an alarm"
        board.set(**{f"in{i}": 0})
    if not xip:
        board.wait("ask power off", lambda s: "supply off" in s["prompt"])
        board.set(vin=0)
        board.wait("ask power on", lambda s: "back on" in s["prompt"])
        board.set(vin=1)


def full_run():
    broker = LocalBroker()
    with Simulation() as board:
        broker.connect(board, 7)
        assert board.state()["ip"] == "10.0.0.77", "DHCP address"
        board.cmd("c=vref&v=3300")
        board.cmd("c=all")
        for name in ("led", "buzzer", "relay"):
            board.result(name, ASK, 60, start=False)
            if name == "led":
                assert board.outputs()["leds"] == 127
            board.cmd(f"c=verdict&i={NAMES.index(name)}&v=1")
        follow_supervision(board)
        state = board.wait("all finished", lambda s: s["current"] is None and s["pending"] == 0)
        wrong = [t for t in state["tests"] if t["status"] != PASS]
        assert not wrong, wrong
        out = board.outputs()
        assert (out["relay"], out["buzzer"], out["leds"]) == (0, 0, 0), out
        events = [text.split()[0] for topic, text in broker.messages if topic == "gsafe/7/event"]
        want = ["TEST"] + [x for i in range(1, 5) for x in (f"ALARM-IN{i}", "CLEAR")] + ["POWER-LOST", "POWER-BACK"]
        assert events == want, events
        time.sleep(5.5)
        json.loads([text for topic, text in broker.messages if topic == "gsafe/7/state"][-1])


def slow_faults():
    with Simulation() as slow, Simulation() as rtc:
        rtc.set(rtc=0)
        slow.set(modem=0)
        slow.cmd(f"c=test&i={NAMES.index('lte')}")
        rtc.result("rtc", FAIL)
        rtc.set(rtc=2)
        assert rtc.result("rtc", FAIL)["value"] < 9750
        rtc.set(rtc=1)
        rtc.cmd(f"c=test&i={NAMES.index('rtc')}")
        time.sleep(2.5)
        rtc.set(rtc=0)
        assert "stopped" in rtc.result("rtc", FAIL, start=False)["detail"]
        assert "AT" in slow.result("lte", FAIL, start=False)["detail"]


def module_faults():
    with Simulation() as board:
        assert "VREFP" in board.result("battery", SKIP)["detail"]
        board.cmd("c=vref&v=3300")
        for name, knobs, back in (("rs232", {"loop232": 0}, {"loop232": 1}), ("eeprom", {"eeprom": 0}, {"eeprom": 1}),
                                  ("eeprom", {"eeprom": 2}, {"eeprom": 1}), ("power", {"vin": 0}, {"vin": 1}),
                                  ("charger", {"vin": 0}, {"vin": 1}), ("charger", {"charger": 0}, {"charger": 1}),
                                  ("battery", {"vin": 0, "mv": 2500}, {"mv": 3850}), ("battery", {"adc": 0}, {"adc": 1}),
                                  ("battery", {"vref": 900}, {"vref": 3300}), ("charger", {"mv": 3850, "charger": 0}, {"vin": 1, "charger": 1}),
                                  ("rs485", {"echo485": 0}, {"echo485": 1}), ("supervision", {"iso": 0}, {"iso": 1})):
            board.set(**knobs)
            time.sleep(0.9)  # inputs and battery are sampled twice a second
            board.result(name, FAIL)
            board.set(**back)
            time.sleep(0.9)
            if name != "supervision":
                board.result(name, PASS)  # battery: without 24 V, so no 10 s wait


def charger_and_battery():
    with Simulation() as board:
        board.cmd("c=vref&v=3300")
        board.set(charger=0, mv=4150)
        time.sleep(0.9)
        assert "full or not fitted" in board.result("charger", SKIP)["detail"]  # dead charger, full battery
        board.set(charger=1, mv=3850)
        board.cmd(f"c=test&i={NAMES.index('charger')}")
        time.sleep(0.5)
        board.set(vin=0)
        assert "24 V was lost" in board.result("charger", FAIL, start=False)["detail"]
        board.set(vin=1, battery=0)
        time.sleep(0.9)
        assert board.state()["mv"] > 4100, "the charger hides the missing battery"
        assert "not fitted" in board.result("battery", FAIL)["detail"]
        board.wait("charger holds the voltage again", lambda s: s["mv"] > 4100, 2)
        assert "full or not fitted" in board.result("charger", SKIP)["detail"]
        board.set(battery=1)
        board.wait("charging again", lambda s: s["chg_stat"] == 0 and s["mv"] > 3800, 2)
        board.cmd(f"c=test&i={NAMES.index('battery')}")
        board.wait("charging off", lambda s: s["chg_stat"] == 1, 2)
        board.cmd("c=stop")
        assert board.state()["chg_stat"] == 0, "Stop must switch charging on again"
        assert "without charging" in board.result("battery", PASS)["detail"]
        assert board.state()["chg_stat"] == 0


def sim_card_fault():
    with Simulation() as board:
        board.set(sim=0)
        assert "SIM" in board.result("lte", FAIL)["detail"]


def person_faults():
    broker = LocalBroker()
    with Simulation() as board:
        broker.connect(board)
        board.cmd(f"c=test&i={NAMES.index('supervision')}")  # wrong input shorted
        board.wait("ask short IN1", lambda s: "Connect to" in s["prompt"])
        board.set(in3=3)
        assert "Wrong pin" in board.result("supervision", FAIL, start=False)["detail"]
        board.set(in3=0)
        time.sleep(0.3)
        board.cmd(f"c=test&i={NAMES.index('supervision')}")
        board.wait("ask short IN1", lambda s: "Connect to" in s["prompt"])
        board.cmd("c=skip")
        board.result("supervision", FAIL, start=False)
        board.cmd(f"c=test&i={NAMES.index('led')}")  # operator says no
        board.result("led", ASK, start=False)
        board.cmd(f"c=verdict&i={NAMES.index('led')}&v=0")
        board.result("led", FAIL, start=False)
        broker.broker.publish = lambda topic, payload: None  # a broker that loses every message
        board.result("mqtt", FAIL)
        board.cmd(f"c=test&i={NAMES.index('supervision')}")
        board.wait("ask short IN1", lambda s: "Connect to" in s["prompt"])
        board.set(in1=3)
        assert "broker" in board.result("supervision", FAIL, start=False)["detail"]
        board.set(in1=0)
        assert board.state()["undelivered"], "the page must show lost alarms"


def supervision_delivery():
    """Every step needs its own answer from the broker."""
    broker = LocalBroker()
    with Simulation() as board:
        broker.connect(board)
        board.cmd(f"c=test&i={NAMES.index('supervision')}")
        for i in range(1, 5):
            board.short(i)
            board.set(**{f"in{i}": 0})
        board.wait("ask power off", lambda s: "supply off" in s["prompt"])
        broker.close()
        board.wait("MQTT lost", lambda s: s["mqtt"] == 0, 5)
        board.set(vin=0)
        assert "24 V lost" in board.result("supervision", FAIL, start=False)["detail"]
        board.set(vin=1)
        time.sleep(0.5)
        board.cmd("c=monitor&v=1")
        board.set(in2=3)
        state = board.wait("undelivered alarms", lambda s: len(s["undelivered"]) == 2, 6)
        assert state["relay"] == 1
        again = LocalBroker(broker.port)
        board.wait("all delivered late", lambda s: s["mqtt"] == 1 and not s["undelivered"], 10)
        events = [text.split()[0] for topic, text in again.messages if topic.endswith("/event")]
        assert events == ["POWER-LOST", "ALARM-IN2"], events
        again.close()
        board.wait("MQTT lost again", lambda s: s["mqtt"] == 0, 5)
        for _ in range(5):
            board.set(in2=0)
            board.wait("clear", lambda s: s["alarms"] == 0)
            board.set(in2=3)
            board.wait("alarm", lambda s: s["alarms"] == 2)
        time.sleep(3.1)
        last = LocalBroker(broker.port)
        board.wait("10 delivered late", lambda s: s["mqtt"] == 1 and not s["undelivered"], 10)
        codes = [(e[2], e[3]) for e in board.state()["events"]]
        assert codes[0] == (LATE, 10) and codes.count((1, 2)) >= 6, codes  # one entry, the alarms are still there
        last.close()
        board.set(in2=0)
        board.wait("undelivered", lambda s: s["undelivered"], 6)
        board.cmd("c=mqtt&v=0&s=0.0.0.0")
        assert board.state()["undelivered"] == [], "no broker any more"


def broker_set_late():
    """A broker that appears during supervision proves nothing about the earlier steps."""
    broker = LocalBroker()
    with Simulation() as board:
        board.cmd(f"c=test&i={NAMES.index('supervision')}")
        board.short(1)
        board.set(in1=0)
        board.wait("ask short IN2", lambda s: s["prompt_arg"] == 2)
        broker.connect(board)
        assert "setting changed" in board.result("supervision", FAIL, start=False)["detail"]


def bridged_inputs(runs=2, pairs=((1, 2), (1, 3), (1, 4), (2, 3), (2, 4), (3, 4))):
    """Two inputs connected together must never pass."""
    def pair(both):
        with Simulation() as board:
            for run in range(runs):
                board.cmd(f"c=test&i={NAMES.index('supervision')}")
                for i in range(1, both[0]):
                    board.short(i)
                    board.set(**{f"in{i}": 0})
                board.wait("ask short", lambda s: "Connect to" in s["prompt"] and s["prompt_arg"] == both[0])
                board.set(**{f"in{i}": 3 for i in both})
                got = board.result("supervision", FAIL, 5, start=False)
                assert "connected together" in got["detail"], got
                board.set(**{f"in{i}": 0 for i in both})
                board.wait("all open", lambda s: s["inputs"] == [0, 0, 0, 0], 2)
    with ThreadPoolExecutor(len(pairs)) as pool:
        list(pool.map(pair, pairs))


def input_states():
    with Simulation() as board:
        start = f"c=test&i={NAMES.index('supervision')}"
        board.set(in2=2)
        time.sleep(0.3)
        got = board.result("supervision", FAIL)
        assert "Resistor" in got["detail"] and got["value"] == 2, got
        board.set(in2=0)
        time.sleep(0.3)
        board.cmd(start)
        board.short(1)
        board.set(in1=0)
        board.wait("ask short IN2", lambda s: s["prompt_arg"] == 2)
        for _ in range(6):  # the wire touches IN1 again; several times, to meet odd and even milliseconds
            board.set(in1=3)
            board.wait("IN1 again", lambda s: s["inputs"][0] == 3, 2)
            board.set(in1=0)
            board.wait("IN1 open", lambda s: s["inputs"][0] == 0, 2)
        time.sleep(1.2)
        board.cmd("c=stop")
        board.cmd(start)
        board.short(1)
        for gap in (0.08, 0.12, 0.2):  # a bouncing contact is not a removed wire
            board.set(in1=0)
            time.sleep(gap)
            board.set(in1=3)
            time.sleep(1.3)
            state = board.state()
            assert "Remove the wire" in state["prompt"] and state["prompt_arg"] == 1, state["prompt"]
        for i in range(1, 4):  # the wire goes straight to the next input
            board.set(**{f"in{i}": 0})
            time.sleep(0.1)
            board.set(**{f"in{i + 1}": 3})
            board.wait(f"ask open IN{i + 1}", lambda s: "Remove the wire" in s["prompt"] and s["prompt_arg"] == i + 1)
        board.set(in4=0)
        board.wait("ask power off", lambda s: "supply off" in s["prompt"])
        board.cmd("c=stop")
        board.cmd(start)
        board.short(1)
        board.set(in1=0)
        board.wait("ask short IN2", lambda s: s["prompt_arg"] == 2)
        board.short(2)
        board.set(in2=1)
        got = board.result("supervision", FAIL, start=False)
        assert "Fault" in got["detail"] and got["value"] == 2, got
        board.set(in2=0)
        time.sleep(0.3)
        board.cmd(start)
        board.short(1)
        board.set(in1=0)
        board.wait("ask short IN2", lambda s: s["prompt_arg"] == 2)
        board.set(in1=3)  # and this time it stays there
        assert "Wrong pin" in board.result("supervision", FAIL, start=False)["detail"]


def line_faults():
    """Cut wire on an input with an end-of-line resistor. An input that was always open never reports one."""
    broker = LocalBroker()
    with Simulation() as board:
        broker.connect(board)

        def log():
            return [(e[2], e[3]) for e in reversed(board.state()["events"]) if e[2] in (1, 2) or e[2] >= LINE_CUT]

        def expect(count):
            board.wait(f"{count} line and alarm events", lambda s: len(log()) >= count, 3)

        def stays(seconds, count):
            time.sleep(seconds)
            assert len(log()) == count, log()
        board.set(in1=2, in4=2)
        board.cmd("c=monitor&v=1")
        stays(1.5, 0)
        board.set(in1=0)  # a short glitch
        time.sleep(0.4)
        board.set(in1=2)
        stays(1.3, 0)
        assert board.outputs()["leds"] & 0x30 == 0x20, "D9 steady green"
        board.set(in1=0)
        board.wait("wire cut", lambda s: s["line_faults"] == 1 and s["buzzer"] == 1 and s["relay"] == 0, 3)
        board.set(in1=2)
        expect(2)
        assert log() == [(LINE_CUT, 1), (LINE_OK, 1)], log()
        board.set(in4=3)  # an alarm and its end are no line fault
        board.wait("alarm", lambda s: s["relay"] == 1 and s["line_faults"] == 0, 2)
        seen = set()
        for _ in range(30):
            seen.add(board.outputs()["leds"] & 0x30)
            time.sleep(0.03)
        assert seen == {0, 0x10}, f"D9 blinks red: {seen}"
        board.set(in4=2)
        stays(1.5, 4)
        board.set(in4=3)
        expect(5)
        board.set(in4=0)  # shorted, then cut
        expect(7)
        assert log()[2:] == [(1, 4), (2, 4), (1, 4), (2, 4), (LINE_CUT, 4)], log()
        assert board.outputs()["relay"] == 0
        board.set(in2=3)  # no resistor: open is normal
        expect(8)
        board.set(in2=0)
        expect(9)
        stays(1.5, 9)
        board.set(in3=1)
        time.sleep(0.4)
        board.set(in3=0)
        stays(1.3, 9)
        board.set(in3=1)
        expect(10)
        board.set(in3=0)
        expect(11)
        assert log()[9:] == [(LINE_FAULT, 3), (LINE_OK, 3)], log()
        time.sleep(0.5)
        sent = [text.split()[0] for topic, text in broker.messages if topic.endswith("/event") and "LINE" in text]
        assert sent == ["LINE-CUT-IN1", "LINE-OK-IN1", "LINE-CUT-IN4", "LINE-FAULT-IN3", "LINE-OK-IN3"], sent
        assert "GSAFE LINE-FAULT-IN3" in board.state()["rx232"]
        board.cmd("c=monitor&v=0")
        board.cmd("c=monitor&v=1")  # a new session does not know the resistor of IN4
        stays(1.5, 11)
        assert board.state()["line_faults"] == 0


def line_fault_kinds():
    with Simulation() as board:
        board.set(in1=2)
        board.cmd("c=monitor&v=1")
        time.sleep(1.5)
        for state, code in ((1, LINE_FAULT), (0, LINE_CUT), (1, LINE_FAULT), (2, LINE_OK)):
            board.set(in1=state)
            board.wait(f"event {code}", lambda s: s["events"][0][2:] == [code, 1], 3)
        assert board.state()["line_faults"] == 0 and board.outputs()["relay"] == 0


def alarm_during_at():
    """A silent modem must not delay an alarm or the web page."""
    with Simulation() as board:
        board.set(modem=0)
        board.cmd("c=monitor&v=1")
        board.cmd("c=at&s=AT")
        began = time.time()
        assert board.state()["at_busy"] == 1
        board.set(in3=3)
        while board.outputs()["relay"] == 0:
            assert time.time() - began < 0.7, "alarm too late"
        board.cmd("c=monitor&v=0")
        board.set(in3=0, modem=1, net=0)
        board.cmd(f"c=test&i={NAMES.index('lte')}")
        board.wait("modem is on", lambda s: "CREG" not in s["prompt"] and "REG: 0,2" in s["at"], 10)
        board.set(modem=0)
        longest = max(timed(board.state) for _ in range(20) if time.sleep(0.1) is None)
        assert longest < 1, longest
        assert "waiting for the network" in board.result("lte", FAIL, start=False)["detail"]


def outputs_and_supervision():
    with Simulation() as board:
        def outputs():
            out = board.outputs()
            return out["relay"], out["buzzer"], out["leds"]
        for name in ("relay&", "buzzer&", "led&i=2&"):
            board.cmd(f"c={name}v=1")
        assert outputs() == (1, 1, 4)
        board.cmd("c=monitor&v=1")
        assert outputs()[:2] == (0, 0), "the relay follows the alarms"
        for name in ("led", "buzzer", "relay", "rtc"):
            board.cmd(f"c=test&i={NAMES.index(name)}", 400)
        assert b"busy" in board.ask("POST", "/api/cmd", "c=test&i=10")[1]
        assert b"busy" not in board.ask("POST", "/api/cmd", "c=vref&v=10")[1]
        board.cmd("c=monitor&v=0")
        for command in (f"c=test&i={NAMES.index('rtc')}", "c=all", "c=stop"):
            for name in ("relay&", "buzzer&", "led&i=2&"):
                board.cmd(f"c={name}v=1")
            board.cmd(command)
            time.sleep(0.1)
            assert outputs() == (0, 0, 0), command
            board.cmd("c=stop")
        board.set(vin=0)
        board.wait("24 V lost", lambda s: s["vin"] == 0)
        board.cmd("c=monitor&v=1")
        state = board.state()
        assert state["power_alarm"] == 1 and state["events"][0][2] == 3 and board.outputs()["buzzer"] == 1, state["events"][0]
        board.wait("message on RS-232", lambda s: "POWER-LOST" in s["rx232"], 2)


def dhcp_lease():
    with Simulation(SIM_LEASE="10") as board:
        assert "IP" in board.result("eth", PASS)["detail"] and board.state()["ip"] == "10.0.0.77"
        board.set(dhcp=2)
        board.wait("refused: address given up", lambda s: s["ip"] == "0.0.0.0", 9)
        assert "IP address was lost" in board.becomes("eth", FAIL)["detail"]
        board.set(dhcp=1)
        board.wait("new address", lambda s: s["ip"] == "10.0.0.77", 9)
        board.set(dhcp=0)
        board.wait("lease over: address given up", lambda s: s["ip"] == "0.0.0.0", 13)
        assert board.result("eth", PASS)["detail"].endswith("static IP"), "waits for the fallback address"


def server_program():
    def server(*options):
        return subprocess.Popen([sys.executable, HERE / "server.py", "--sim", *map(str, options)], stdin=subprocess.DEVNULL,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    web, port = free_ports(), free_ports()
    first = server("--web", web, "--port", port)
    board = Board("127.0.0.1", web, web + 1)

    def connected():
        try:
            return board.state()["mqtt"] == 1
        except OSError:
            return False
    try:
        for _ in range(100):
            if connected():
                break
            time.sleep(0.1)
        for options in (("--web", web, "--port", free_ports()), ("--web", free_ports(), "--port", port)):
            second = server(*options)
            text = second.communicate(timeout=15)[0]
            assert second.returncode == 1 and text.count("\n") == 1 and "in use" in text, text
        assert board.state()["broker_port"] == port, "the first board must keep its broker"
        own = subprocess.run(["pgrep", "-P", str(first.pid), "gsafe_sim"], capture_output=True, text=True).stdout.split()
        assert len(own) == 1, own
        os.kill(int(own[0]), signal.SIGKILL)  # the simulation dies
        text = first.communicate(timeout=15)[0]
        assert first.returncode == 1 and "simulation stopped" in text and "Traceback" not in text, text
        first = server("--web", web, "--port", port)
        time.sleep(2)
    finally:
        first.send_signal(signal.SIGTERM)
        text = first.communicate(timeout=10)[0]
    assert "Traceback" not in text, text
    try:
        board.state()
        raise AssertionError("simulation still runs")
    except OSError:
        pass


def manual():
    with Simulation() as board:
        for i in range(7):
            board.cmd(f"c=led&i={i}&v=1")
            assert board.outputs()["leds"] == 1 << i
            board.cmd(f"c=led&i={i}&v=0")
        for name in ("relay", "buzzer"):
            board.cmd(f"c={name}&v=1")
            assert board.outputs()[name] == 1
            board.cmd(f"c={name}&v=0")
            assert board.outputs()[name] == 0
        hard = '<b>"\\&= é\n'
        board.cmd("c=tx232&s=" + "".join(f"%{b:02X}" for b in hard.encode()))
        board.wait("RS-232 text", lambda s: s["rx232"].startswith('<b>"\\&= '))
        board.cmd("c=tx485&s=xin+chao")
        assert board.state()["rx485"] == "xin chao"
        board.cmd("c=tx232&s=" + "%01" * 256)  # full binary buffers must still fit in the answer
        board.cmd("c=tx485&s=" + "%01" * 256)
        assert board.wait("256 bytes", lambda s: len(s["rx232"]) == 256)["rx485"] == "\1" * 256
        board.cmd("c=ltepower")
        time.sleep(2.8)
        board.cmd("c=at&s=ATI")
        board.wait("modem answer", lambda s: "NEOWAY" in s["at"], 2)
        board.cmd("c=at&s=AT$BIN")
        board.wait("binary modem answer", lambda s: len(s["at"]) == 256, 2)
        size = len(board.ask("GET", "/api/state")[1])
        print(f"    /api/state with three full binary buffers: {size} bytes")
        assert size < 8000  # RESPONSE_MAX is 9216: room for longer prompts and events
        board.cmd("c=vref&v=3000")
        board.wait("battery with the new VREFP", lambda s: s["vref_set"] == 1 and abs(s["mv"] - 3500) < 5, 2)
        board.cmd("c=vref&v=3300")
        percents = []
        for mv in (3000, 3500, 3700, 3850, 4180):
            board.set(mv=mv)
            percents.append(board.wait("battery level", lambda s: abs(s["mv"] - mv) < 8, 3)["percent"])
        assert percents == sorted(percents) and percents[0] <= 1 and percents[-1] >= 97, percents
        board.cmd("c=monitor&v=1")
        board.cmd("c=relay&v=0", 400)  # supervision owns the relay
        board.set(in2=3)
        board.wait("alarm", lambda s: s["alarms"] == 2 and s["relay"] == 1 and s["buzzer"] == 1, 2)
        assert "GSAFE ALARM-IN2" in board.wait("RS-232 alarm", lambda s: s["rx232"], 2)["rx232"]
        board.set(in2=0)
        board.wait("alarm over", lambda s: s["alarms"] == 0 and s["relay"] == 0, 2)
        board.cmd("c=monitor&v=0")
        board.cmd(f"c=test&i={NAMES.index('led')}")
        board.cmd("c=buzzer&v=1", 400)  # refused while a test runs
        board.cmd("c=stop")
        assert board.outputs()["leds"] == 0
        for bad in ("", "c=", "c=nothing", "c=led&i=7&v=1", "c=test&i=14", "c=test&i=x", "c=vref&v=99999999999", "c=vref&v=10",
                    "c=mqtt&v=1884&s=1.2.3", "c=mqtt&v=1884&s=1.2.3.256", "c=mqtt&v=70000&s=1.2.3.4", "c=tx232&s=%4", "c=tx232&s=" + "a" * 300):
            board.cmd(bad, 400)
        web_server(board)


def web_server(board):
    """Safe on a real board: changes no output."""
    def raw(*parts, pause=0.05, wait=6):
        link = socket.create_connection((board.address, board.port), 6)
        link.settimeout(wait)
        answer = b""
        try:
            for part in parts:
                link.sendall(part)
                time.sleep(pause)
            while chunk := link.recv(4096):
                answer += chunk
        except OSError:
            pass
        link.close()
        return answer
    status, page = board.ask("GET", "/")
    assert status == 200 and page[:2] == b"\x1f\x8b", "page must be gzip"
    assert board.ask("GET", "/nothing")[0] == 404
    assert b" 200 " in raw(*[bytes([b]) for b in b"GET /api/state HTTP/1.1\r\nHost: x\r\n\r\n"], pause=0.01)
    body = b"c=nothing"
    assert b" 400 " in raw(b"POST /api/cmd HTTP/1.1\r\nContent-Length: %d\r\n\r\n" % len(body), body[:4], body[4:])
    for junk in (b"\0" * 100 + b"\r\n\r\n", b"GET / HTTP/1.1\r\nX: " + b"a" * 5000 + b"\r\n\r\n",
                 b"POST /api/cmd HTTP/1.1\r\nContent-Length: 99999999\r\n\r\nx", b"POST /api/cmd HTTP/1.1\r\nContent-Length: -1\r\n\r\n"):
        assert b" 200 " not in raw(junk), junk[:40]
    idle = [socket.create_connection((board.address, board.port), 6) for _ in range(4)]
    began = time.time()
    board.state()
    print(f"    /api/state with 4 idle connections: {(time.time() - began) * 1000:.0f} ms")
    for link in idle:
        link.close()
    with ThreadPoolExecutor(3) as pool:
        times = list(pool.map(lambda _: timed(board.state), range(60)))
    print(f"    60 requests, 3 at a time: longest {max(times) * 1000:.0f} ms")


def timed(function):
    began = time.time()
    function()
    return time.time() - began


def slowest_tests():
    """The page gives up on a request after 2 s, so no test may block for long."""
    with Simulation() as first, Simulation() as board:
        assert first.state()["boot"] != board.state()["boot"], "every start needs its own number"
        board.set(loop232=0, echo485=0)
        for name in ("rs232", "rs485"):
            board.cmd(f"c=test&i={NAMES.index(name)}")
            longest = 0
            while board.test(name)["status"] in (NOT_RUN, RUNNING):
                longest = max(longest, timed(board.state))
            assert board.test(name)["status"] == FAIL and longest < 0.9, (name, longest)
            print(f"    /api/state during the failing {name} test: longest {longest * 1000:.0f} ms")


def reconnect():
    broker = LocalBroker()
    with Simulation() as board:
        broker.connect(board)
        port = broker.port
        broker.close()
        board.wait("MQTT lost", lambda s: s["mqtt"] == 0, 15)
        again = LocalBroker(port)
        board.wait("MQTT back", lambda s: s["mqtt"] == 1, 20)
        board.result("mqtt", PASS)
        for writer in list(again.broker.clients):  # a command over MQTT works like one from the page
            again.loop.call_soon_threadsafe(again.broker.publish, "gsafe/1/cmd", b"c=relay&v=1")
            break
        board.wait("relay by MQTT", lambda s: s["relay"] == 1, 3)
        board.set(link=0)
        time.sleep(1)


def back(board):
    """MQTT is connected again and logged: the event follows the connection by up to 0.2 s."""
    return board.wait("MQTT back", lambda s: s["mqtt"] == 1 and s["events"][0][2] == BROKER_BACK, 20)


def lost_link():
    """A connection lost after its test passed turns the result to Fail until the test runs again."""
    broker = LocalBroker()
    with Simulation() as board:
        broker.connect(board)
        time.sleep(0.5)
        assert board.connections() == [], "the first connection is not an event"

        def unplug():
            board.set(link=0)
            time.sleep(1)
            board.set(link=1)
            return back(board)
        unplug()
        assert sorted(board.connections()) == [LINK_LOST, LINK_BACK, BROKER_LOST, BROKER_BACK], board.connections()
        assert board.test("eth")["status"] == board.test("mqtt")["status"] == NOT_RUN, "not tested yet"
        board.result("eth", PASS)
        board.result("mqtt", PASS)
        tests = unplug()["tests"]
        assert tests[0]["status"] == FAIL and "LAN link was lost" in tests[0]["detail"], tests[0]
        assert tests[1]["status"] == FAIL and "connection was lost" in tests[1]["detail"], tests[1]
        assert len(board.connections()) == 8, board.connections()
        board.result("eth", PASS)
        assert board.test("mqtt")["status"] == FAIL, "only the repeated test may pass"
        board.result("mqtt", PASS)


def lost_broker():
    broker = LocalBroker()
    with Simulation() as board:
        broker.connect(board)
        board.result("eth", PASS)
        board.result("mqtt", PASS)
        board.cmd(f"c=mqtt&i=2&v={broker.port}&s=127.0.0.1")  # a new address is not a fault
        for _ in range(20):
            assert board.test("mqtt")["status"] == PASS
            time.sleep(0.05)
        board.wait("MQTT connected again", lambda s: s["mqtt"] == 1)
        assert board.connections() == [], board.connections()
        broker.close()
        board.becomes("mqtt", FAIL)
        assert board.connections() == [BROKER_LOST] and board.test("eth")["status"] == PASS
        again = LocalBroker(broker.port)
        back(board)
        assert board.connections() == [BROKER_LOST, BROKER_BACK] and board.test("mqtt")["status"] == FAIL
        board.result("mqtt", PASS)
        board.cmd("c=mqtt&i=2&v=1&s=127.0.0.1")  # nobody listens there
        time.sleep(3)
        assert board.test("mqtt")["status"] == PASS, "still time to connect"
        board.becomes("mqtt", FAIL, 15)
        again.close()


def live_values():
    """24 V and battery are measured all the time: an old Pass must not contradict them."""
    with Simulation() as board:
        board.cmd("c=vref&v=3300")
        time.sleep(0.6)
        board.set(vin=0, adc=0)
        time.sleep(2.5)
        assert board.test("power")["status"] == board.test("battery")["status"] == NOT_RUN
        for name, knobs, back in (("power", {"vin": 0}, {"vin": 1}), ("battery", {"adc": 0}, {"adc": 1}),
                                  ("battery", {"mv": 2500}, {"mv": 3850})):
            board.set(vin=int(name == "power"), adc=1)  # without 24 V the battery test needs no 10 s
            time.sleep(0.9)
            passed = board.result(name, PASS)
            board.set(**knobs)
            failed = board.becomes(name, FAIL)
            assert "after this test passed" in failed["detail"] and failed["ms"] > passed["ms"], failed
            board.set(**back)
            time.sleep(0.9)
            assert board.test(name)["status"] == FAIL, "stays Fail until tested again"
            board.result(name, PASS)
        board.set(vin=1)
        time.sleep(0.5)
        board.result("power", PASS)
        board.cmd(f"c=test&i={NAMES.index('supervision')}")
        for i in range(1, 5):
            board.short(i)
            board.set(**{f"in{i}": 0})
        board.wait("ask power off", lambda s: "supply off" in s["prompt"])
        board.set(vin=0)
        board.wait("ask power on", lambda s: "back on" in s["prompt"])
        time.sleep(0.5)
        assert board.test("power")["status"] == PASS, "24 V is off because the test asked for it"
        board.cmd("c=skip")
        board.result("supervision", FAIL, start=False)
        board.becomes("power", FAIL)


def xip_static():
    with Simulation(SIM_XIP="1", SIM_NO_DHCP="1") as board:
        state = board.wait("static address", lambda s: s["ip"] == "192.168.100.200", 15)
        board.cmd("c=vref&v=3300")
        assert "Remove 24 V" in board.result("battery", SKIP)["detail"]
        board.set(vin=0)
        board.result("battery", PASS)
        board.set(vin=1)
        time.sleep(0.5)
        assert state["xip"] == 1 and state["dhcp"] != 1
        board.cmd("c=all")
        for name, status in (("mqtt", SKIP), ("charger", SKIP), ("rs485", SKIP), ("led", ASK)):
            board.result(name, status, 60, start=False)
        for name in ("led", "buzzer", "relay"):
            board.result(name, ASK, 20, start=False)
            board.cmd(f"c=verdict&i={NAMES.index(name)}&v=1")
        follow_supervision(board, xip=True)
        board.result("supervision", PASS, start=False)
        board.cmd("c=charge&v=0", 400)
        board.cmd("c=tx485&s=x", 400)


def main():
    if len(sys.argv) == 3 and sys.argv[1] == "--board":
        web_server(Board(sys.argv[2], 80))
        print("[PASS] web server")
        return 0
    subprocess.run(["make", "-s", "-C", str(HERE / "sim")], check=True, stdout=subprocess.DEVNULL)
    began, bad = time.time(), 0
    checks = (full_run, slow_faults, module_faults, sim_card_fault, person_faults, manual, reconnect, lost_link, lost_broker,
              live_values, xip_static, charger_and_battery, supervision_delivery, input_states,
              alarm_during_at, outputs_and_supervision, dhcp_lease, server_program, broker_set_late, bridged_inputs, slowest_tests,
              line_faults, line_fault_kinds)
    with ThreadPoolExecutor(len(checks)) as pool:
        for check, job in [(c, pool.submit(timed, c)) for c in checks]:
            try:
                print(f"[PASS] {check.__name__} ({job.result():.0f} s)", flush=True)
            except Exception:
                bad += 1
                print(f"[FAIL] {check.__name__}\n{traceback.format_exc()}", flush=True)
    print(f"{len(checks) - bad}/{len(checks)} passed in {time.time() - began:.0f} s")
    return bad != 0


if __name__ == "__main__":
    sys.exit(main())
