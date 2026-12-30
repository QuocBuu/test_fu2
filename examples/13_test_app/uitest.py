#!/usr/bin/env python3
"""Test of the web page in a real browser, on a simulated board (about 2.5 minutes, needs Firefox and geckodriver):
  python3 uitest.py [--dark] [output directory]        screenshots go there, default ../build/uitest"""
import argparse
import base64
import json
import shutil
import signal
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

from selftest import FAIL, NAMES, OUT, PASS, LocalBroker, Simulation, free_ports

SUPERVISION = NAMES.index("supervision")


class Browser:
    def __init__(self, out, dark):
        self.out, self.session = out, None
        program = shutil.which("geckodriver") or shutil.which("firefox.geckodriver") or "/snap/bin/firefox.geckodriver"
        if not Path(program).exists():
            sys.exit("geckodriver not found. Install Firefox and geckodriver.")
        self.port = free_ports()
        self.log = open(out / "geckodriver.log", "w")
        self.driver = subprocess.Popen([program, "--port", str(self.port)], stdin=subprocess.DEVNULL, stdout=self.log, stderr=self.log)
        for _ in range(60):
            try:
                self.call("GET", "/status")
                break
            except OSError:
                time.sleep(0.3)
        prefs = {"ui.systemUsesDarkTheme": int(dark), "layout.css.prefers-color-scheme.content-override": 0 if dark else 1}
        answer = self.call("POST", "/session", {"capabilities": {"alwaysMatch": {
            "moz:firefoxOptions": {"args": ["-headless"], "prefs": prefs}}}})
        self.session = "/session/" + answer["sessionId"]

    def call(self, method, path, body=None):
        request = urllib.request.Request(f"http://127.0.0.1:{self.port}{path}", method=method,
                                         data=None if body is None else json.dumps(body).encode(),
                                         headers={"Content-Type": "application/json"})
        try:
            with urllib.request.urlopen(request, timeout=60) as answer:
                return json.load(answer)["value"]
        except urllib.error.HTTPError as error:
            raise RuntimeError(error.read()[:600]) from None

    def close(self):
        try:
            if self.session:
                self.call("DELETE", self.session)
        finally:
            self.driver.terminate()
            self.driver.wait()
            self.log.close()

    def js(self, code, *values):
        return self.call("POST", self.session + "/execute/sync", {"script": code, "args": list(values)})

    def eval(self, code):  # sees the variables of the page script, such as S
        return self.js("return window.eval(arguments[0])", code)

    def open(self, url):
        self.call("POST", self.session + "/url", {"url": url})

    def size(self, width, height):
        self.call("POST", self.session + "/window/rect", {"width": width, "height": height})

    def shot(self, name):
        (self.out / f"{name}.png").write_bytes(base64.b64decode(self.call("GET", self.session + "/screenshot")))

    def click(self, query):
        self.js("const e=document.querySelector(arguments[0]);"
                "if(e.disabled||!e.offsetParent)throw Error('not clickable: '+arguments[0]);e.click()", query)

    def text(self, query):
        return self.js("return document.querySelector(arguments[0]).innerText", query)

    def shown(self, query):
        return self.js("return !document.querySelector(arguments[0]).hidden", query)

    def fill(self, query, value):
        self.js("const e=document.querySelector(arguments[0]);e.value=arguments[1];e.dispatchEvent(new Event('input'))", query, value)

    def until(self, code, seconds=30):
        end = time.time() + seconds
        while time.time() < end:
            if self.eval(f"!!({code})"):
                return
            time.sleep(0.15)
        raise AssertionError(f"timeout: {code}\n" + self.js("return document.body.innerText")[:1500])

    def note(self, part):
        """A short message in the summary line."""
        self.until(f"document.querySelector('#sum').innerText.includes({json.dumps(part)})", 3)

    def rows(self):
        return self.js("return [...document.querySelectorAll('#tests tr')].map(r=>[r.cells[1].innerText,r.cells[2].innerText])")

    def report(self):
        self.eval("window.report=null;URL.createObjectURL=b=>{b.text().then(t=>window.report=t);return 'blob:x'};"
                  "HTMLAnchorElement.prototype.click=()=>{};0")
        self.click("#report")
        self.until("window.report", 3)
        return json.loads(self.eval("window.report"))


def prompt(page, begin, i=None):
    page.until(f"S.prompt.startsWith('{begin}')" + (f"&&S.prompt_arg=={i}" if i else ""))


def start(page, board, broker):
    page.size(1240, 1000)
    page.open(f"http://127.0.0.1:{board.port}/")
    page.until("S")
    assert page.shown("#needv") and page.js("return document.querySelector('#vref').value") == ""
    page.shot("01_start")
    page.click("#report")
    page.note("serial number is empty")
    page.fill("#serial", "G6-001")
    for value in ("3300.5", "999"):
        page.fill("#vref", value)
        page.click("#setv")
        page.note("whole number")
    page.fill("#bip", "1.2.3")
    page.click("#bmq")
    page.note("IP address")
    page.fill("#t232", "Kiểm tra dấu tiếng Việt " * 9)
    page.click("#b232")
    page.note("too long")
    page.fill("#t232", "Chào é")
    page.click("#b232")
    page.until("document.querySelector('#r232').innerText=='Chào é'", 5)
    page.fill("#vref", "3280")
    page.click("#setv")
    page.until("document.querySelector('#needv').hidden")
    page.fill("#bip", "127.0.0.1")
    page.fill("#bport", broker.port)
    page.click("#bmq")
    page.until("S.mqtt==1")
    page.click("#leds button:nth-child(2)")
    page.until("S.leds==2")
    page.click("#leds button:nth-child(2)")
    page.until("S.leds==0")
    page.click("#b485")
    page.until("S.rx485=='GSafe 485'")


def test_all(page, board):
    page.click("#all")
    for name in ("led", "buzzer", "relay"):
        page.until(f"S.current=={NAMES.index(name)}&&S.tests[S.current].status==5&&!document.querySelector('#yes').hidden", 80)
        if name == "led":
            page.shot("02_question")
        page.click("#yes")
    for i in range(1, 5):
        prompt(page, "Connect", i)
        if i == 2:
            time.sleep(0.6)
            page.shot("03_guided")
        board.set(**{f"in{i}": 3})
        prompt(page, "Alarm detected")
        board.set(**{f"in{i}": 0})
    prompt(page, "Switch")
    board.set(vin=0)
    prompt(page, "Running on battery")
    board.set(vin=1)
    page.until("S.current===null&&S.pending==0")
    time.sleep(0.6)
    page.shot("04_done")
    assert page.text("#sum").startswith("14 passed"), page.text("#sum")
    assert all("ago" in detail or "just now" in detail for _, detail in page.rows()), page.rows()
    report = page.report()
    assert report["connection"] == "ok" and report["serial"] == "G6-001" and all(t["status"] == PASS for t in report["tests"])


def lost_connection(page, board):
    board.set(link=0)
    began = time.time()
    page.until("lost", 15)
    print(f"    connection lost shown after {time.time() - began:.1f} s")
    assert time.time() - began < 7
    time.sleep(0.3)
    page.shot("05_unplugged")
    rows = page.rows()
    assert [r[0] for r in rows] == ["Fail"] * 2 + ["Old: Pass"] * 12 and rows[0][1] == "No connection to the board", rows
    enabled = page.js("return [...document.querySelectorAll('button')].filter(b=>!b.disabled&&b.offsetParent).map(b=>b.id)")
    assert enabled == ["report"], enabled
    assert "Unknown" in page.text("#ins") and page.text("#pct") == "Unknown" and "No answer" in page.text("#net")
    report = page.report()
    assert report["connection"] == "lost" and [t["status"] for t in report["tests"]] == [FAIL] * 2 + [PASS] * 12
    page.size(500, 1000)
    assert page.js("return document.documentElement.scrollWidth<=innerWidth"), "page is wider than a phone"
    page.shot("06_unplugged_phone")
    page.size(1240, 1000)
    board.set(link=1)
    page.until("!lost&&S.mqtt==1", 20)
    time.sleep(0.7)
    page.shot("07_plugged_in")
    rows = page.rows()
    assert [r[0] for r in rows] == ["Fail"] * 2 + ["Pass"] * 12 and "was lost" in rows[0][1] and "was lost" in rows[1][1], rows
    assert "LAN link lost" in page.text("#events") and not page.shown("#restarted")
    for i in (0, 1):
        page.click(f"#tests tr:nth-child({i + 1}) button")
        page.until(f"S.tests[{i}].status==2&&S.current===null")


def lost_during_question(page, board):
    page.click(f"#tests tr:nth-child({SUPERVISION + 1}) button")
    prompt(page, "Connect")
    board.set(link=0)
    page.until("lost", 15)
    time.sleep(0.3)
    assert not page.shown("#ask") and page.rows()[SUPERVISION][0] == "Unknown"
    board.set(link=1)
    page.until("!lost&&!document.querySelector('#ask').hidden", 20)
    page.click("#skip")
    page.until("S.current===null")


def supervision(page, board, broker):
    page.click("#mon")
    page.until("S.monitor")
    time.sleep(0.6)
    locked = page.js("return [...document.querySelectorAll('#tests button')].map(b=>b.disabled)")
    assert locked == [True] * 13 + [False], locked
    broker.close()
    page.until("!S.mqtt", 10)
    board.set(in3=1, in1=3)
    page.until("S.undelivered.length", 10)
    time.sleep(0.6)
    page.shot("08_not_delivered")
    assert "not delivered" in page.text("#und") and "not delivered" in page.text("#events")
    board.set(in1=0)
    page.until("document.querySelector('#monText').innerText.includes('Line fault on IN3')", 5)
    broker = LocalBroker(broker.port)
    page.until("S.mqtt==1&&!S.undelivered.length", 15)
    time.sleep(0.6)
    assert "late message" in page.text("#events")
    board.set(in3=0, in2=3)
    page.until("S.alarms==2")
    page.size(500, 1000)
    page.shot("09_alarm_phone")
    page.size(1240, 1000)
    board.set(in2=0)
    page.until("S.alarms==0")
    board.set(in4=2)
    time.sleep(1.5)
    board.set(in4=0)  # the wire to the end-of-line resistor is cut
    page.until("S.line_faults==8", 4)
    time.sleep(0.6)
    page.shot("12_wire_cut")
    assert "Wire cut" in page.text("#ins") and "Line fault on IN4" in page.text("#monText") and "wire cut" in page.text("#events")
    assert page.eval("S.relay") == 0
    page.click("#mon")
    page.until("!S.monitor")


def restart(page, board):
    page.click(f"#tests tr:nth-child({SUPERVISION + 1}) button")
    prompt(page, "Connect", 1)
    board.set(in1=3)
    prompt(page, "Alarm detected")
    board.process.send_signal(signal.SIGKILL)
    board.process.wait()
    page.fill("#serial", "G6-009")  # typed too early: the old results must keep the old serial number
    board.process = subprocess.Popen([str(OUT / "gsafe_sim"), str(board.port)], stdin=subprocess.DEVNULL, stdout=board.log, stderr=board.log)
    page.until("!document.querySelector('#restarted').hidden", 20)
    time.sleep(0.6)
    page.shot("10_restarted")
    message = page.text("#rtext")
    assert "during the test (Supervision" in message and "Remove the wire from IN1" in message, message
    assert page.js("return document.querySelector('#serial').value+document.querySelector('#vref').value") == ""
    page.click("#report")
    page.note("serial number is empty")
    page.fill("#serial", "G6-002")
    before = page.report()["restarts"][0]
    assert before["serial"] == "G6-001" and before["results_before"]["rtc"] == "Pass", before
    page.click("#rok")
    assert not page.shown("#restarted")
    page.eval("checkRestart({...S,boot:S.boot+1,ms:0},0)")  # another board that has run longer than this one
    assert page.shown("#restarted") and page.js("return document.querySelector('#serial').value") == ""


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--dark", action="store_true", help="use the dark colours")
    parser.add_argument("output", nargs="?", type=Path, default=OUT.parent / "uitest")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    subprocess.run(["make", "-s", "-C", str(Path(__file__).resolve().parent / "sim")], check=True)
    page, broker = Browser(args.output, args.dark), LocalBroker()
    try:
        with Simulation() as board:
            for step, values in ((start, (broker,)), (test_all, ()), (lost_connection, ()), (lost_during_question, ()),
                                 (supervision, (broker,)), (restart, ())):
                step(page, board, *values)
                print(f"[PASS] {step.__name__}", flush=True)
            page.size(900, 900)
            page.open(f"http://127.0.0.1:{board.bench}/")
            time.sleep(1)
            page.shot("11_bench")
            assert "Board outputs" in page.text("#out")
            page.click("[aria-label='IN2 Resistor']")
            time.sleep(0.6)
            assert board.outputs()["in2"] == 2
    finally:
        page.close()
    print(f"[PASS] web page, screenshots in {args.output}")


if __name__ == "__main__":
    main()
