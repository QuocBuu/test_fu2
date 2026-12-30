#!/usr/bin/env python3
"""Local test server: MQTT broker, board finder and alarm log. Needs only the Python standard library.

  python3 server.py --sim                 run the simulated board and connect it
  python3 server.py                       find the board on the LAN and connect it
  python3 server.py --board 192.168.100.50 [--id 2]

The broker (MQTT 3.1.1, QoS 0, no password) listens on port 1884, on this PC's LAN address only.
"""
import argparse
import asyncio
import http.client
import ipaddress
import json
import os
import re
import signal
import socket
import subprocess
import sys
import urllib.parse
import urllib.request
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime
from pathlib import Path

HERE = Path(__file__).resolve().parent
OUT = HERE.parent / "build" / "sim"


def matches(pattern, topic):
    want, have = pattern.split("/"), topic.split("/")
    for i, part in enumerate(want):
        if part == "#":
            return True
        if i >= len(have) or part not in ("+", have[i]):
            return False
    return len(want) == len(have)


class Broker:
    def __init__(self, on_message=lambda topic, payload: None):
        self.clients = {}  # writer -> subscribed patterns
        self.on_message = on_message

    @staticmethod
    def packet(kind, body):
        size, header = len(body), bytearray([kind])
        while True:
            size, digit = size // 128, size % 128
            header.append(digit | (128 if size else 0))
            if not size:
                return bytes(header) + body

    def publish(self, topic, payload):
        name = topic.encode()
        data = self.packet(0x30, len(name).to_bytes(2, "big") + name + payload)
        for writer, patterns in list(self.clients.items()):
            if any(matches(p, topic) for p in patterns):
                writer.write(data)
        self.on_message(topic, payload)

    async def read(self, reader):
        kind, size, shift = (await reader.readexactly(1))[0], 0, 0
        while True:
            digit = (await reader.readexactly(1))[0]
            size |= (digit & 127) << shift
            shift += 7
            if digit < 128:
                break
            if shift > 21:
                raise ValueError("bad length")
        if size > 65536:
            raise ValueError("packet too large")
        return kind, await reader.readexactly(size)

    async def client(self, reader, writer):
        try:
            kind, body = await asyncio.wait_for(self.read(reader), 5)
            if kind != 0x10 or body[:7] != b"\0\4MQTT\4":
                return
            alive = int.from_bytes(body[8:10], "big")
            self.clients[writer] = []
            writer.write(b"\x20\2\0\0")
            while True:
                kind, body = await asyncio.wait_for(self.read(reader), alive * 1.5 if alive else None)
                if kind >> 4 == 3:
                    end = 2 + int.from_bytes(body[:2], "big")
                    topic, qos = body[2:end].decode(), kind >> 1 & 3
                    if qos == 1:
                        writer.write(b"\x40\2" + body[end:end + 2])
                    self.publish(topic, body[end + (2 if qos else 0):])
                elif kind >> 4 == 8:
                    at, granted = 2, b""
                    while at < len(body):
                        size = int.from_bytes(body[at:at + 2], "big")
                        self.clients[writer].append(body[at + 2:at + 2 + size].decode())
                        at, granted = at + size + 3, granted + b"\0"
                    writer.write(self.packet(0x90, body[:2] + granted))
                elif kind >> 4 == 12:
                    writer.write(b"\xd0\0")
                elif kind >> 4 == 14:
                    return
                await writer.drain()
        except (asyncio.IncompleteReadError, asyncio.TimeoutError, ConnectionError, ValueError, UnicodeDecodeError):
            pass
        finally:
            self.clients.pop(writer, None)
            writer.close()


def state(host, timeout=3.0):
    with urllib.request.urlopen(f"http://{host}/api/state", timeout=timeout) as answer:
        data = json.load(answer)
    if data.get("app") != "gsafe-test":
        raise ValueError("not a GSafe board")
    return data


def command(host, name, **fields):
    body = urllib.parse.urlencode({"c": name, **fields}).encode()
    with urllib.request.urlopen(f"http://{host}/api/cmd", data=body, timeout=5) as answer:
        return json.load(answer)["ok"] == 1


def local_networks():
    """IPv4 networks of real interfaces, without loopback and VPN; larger than /24 is cut to our /24."""
    text = subprocess.run(["ip", "-4", "-o", "addr"], capture_output=True, text=True).stdout
    found = re.findall(r"^\d+: (\S+)\s+inet (\S+)", text, re.M)
    result = []
    for name, address in found:
        if re.match(r"lo|tailscale|docker|veth|br-|tun|wg", name):
            continue
        ip = ipaddress.ip_interface(address)
        result.append(ipaddress.ip_network(f"{ip.ip}/{max(24, ip.network.prefixlen)}", strict=False))
    return result


def find_board():
    hosts = [str(h) for net in local_networks() for h in net.hosts()]

    def probe(host):
        try:
            socket.create_connection((host, 80), 0.6).close()
            state(host)
            return host
        except (OSError, ValueError):
            return None
    with ThreadPoolExecutor(64) as pool:
        return [h for h in pool.map(probe, hosts) if h]


def address_towards(host):
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.connect((host, 80))
        return s.getsockname()[0]


def check_free(port, option):
    with socket.socket() as probe:
        probe.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            probe.bind(("127.0.0.1", port))
        except OSError:
            sys.exit(f"Port {port} is in use, perhaps by another server.py. Stop that one or choose another port with {option}.")


async def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--sim", action="store_true", help="run the simulated board")
    parser.add_argument("--board", help="board address, when the search does not find it")
    parser.add_argument("--id", type=int, default=1, help="board number in the MQTT topics")
    parser.add_argument("--port", type=int, default=1884, help="broker port")
    parser.add_argument("--web", type=int, default=8080, help="web port of the simulation")
    args = parser.parse_args()
    loop, simulation = asyncio.get_running_loop(), None
    task = asyncio.current_task()
    for number in (signal.SIGTERM, signal.SIGHUP):
        if signal.getsignal(number) != signal.SIG_IGN:  # nohup ignores SIGHUP on purpose
            loop.add_signal_handler(number, task.cancel)
    if args.sim:  # the simulation needs both ports: never talk to somebody else's board there
        check_free(args.web, "--web")
        check_free(args.web + 1, "--web")
    OUT.mkdir(parents=True, exist_ok=True)
    log = open(OUT.parent / "mqtt_log.txt", "a", encoding="utf-8")

    def show(topic, payload):
        line = f"{datetime.now():%Y-%m-%d %H:%M:%S} {topic} {payload.decode(errors='replace')}"
        log.write(line + "\n")
        log.flush()
        if not topic.endswith("/state"):
            print(line, flush=True)

    try:
        if args.sim:
            host = f"127.0.0.1:{args.web}"
        elif args.board:
            host = args.board
        else:
            print("Searching the LAN for the board...", flush=True)
            boards = await loop.run_in_executor(None, find_board)
            if len(boards) != 1:
                sys.exit("Found several boards: " + ", ".join(boards) + ". Choose one with --board." if boards else
                         "No board found. Read its IP in the UART log, then run: python3 server.py --board <IP>")
            host = boards[0]
        mine = "127.0.0.1" if args.sim else address_towards(host.split(":")[0])
        try:
            server = await asyncio.start_server(Broker(show).client, mine, args.port)
        except OSError as error:
            sys.exit(f"Cannot open the broker port {args.port} on {mine} ({error.strerror}). Stop the program that uses it, "
                     "or choose another port with --port.")
        if args.sim:
            if subprocess.run(["make", "-s", "-C", str(HERE / "sim")]).returncode != 0:
                sys.exit("Cannot build the simulation, see the messages above.")
            simulation = subprocess.Popen([str(OUT / "gsafe_sim"), str(args.web)], stdout=subprocess.DEVNULL)
            await asyncio.sleep(0.3)

        def check_simulation():
            if simulation and simulation.poll() is not None:
                sys.exit("The simulation stopped. Start server.py again.")
        for attempt in range(50):
            check_simulation()
            try:
                await loop.run_in_executor(None, lambda: command(host, "mqtt", i=args.id, v=args.port, s=mine))
                break
            except (OSError, http.client.HTTPException) as error:
                if attempt == 49:
                    sys.exit(f"Cannot send commands to board {host}: {error}")
                await asyncio.sleep(0.2)
        print(f"Board web : http://{host}/")
        if args.sim:
            print(f"Bench     : http://127.0.0.1:{args.web + 1}/")
        print(f"Broker    : {mine}:{args.port}, topic gsafe/{args.id}/event | state | cmd\nCtrl+C to stop.", flush=True)

        async def keep_connected():  # a board reset forgets the broker address
            while True:
                await asyncio.sleep(5)
                check_simulation()
                try:
                    now = await loop.run_in_executor(None, state, host)
                    if now["broker_port"] == 0:
                        await loop.run_in_executor(None, lambda: command(host, "mqtt", i=args.id, v=args.port, s=mine))
                except (OSError, ValueError, http.client.HTTPException):
                    pass
        async with server:  # it already accepts clients
            await keep_connected()
    finally:
        if simulation:
            simulation.terminate()
            simulation.wait()


if __name__ == "__main__":
    os.environ.setdefault("PYTHONUNBUFFERED", "1")
    try:
        asyncio.run(main())
    except (KeyboardInterrupt, asyncio.CancelledError):
        pass
