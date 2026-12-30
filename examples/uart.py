#!/usr/bin/env python3
"""UART tool for the GSafe board: every key goes to the board at once, without Enter. Ctrl+C ends it.

  ./uart.py                          find the USB-UART adapter, 19200 8N1
  ./uart.py /dev/ttyUSB1             use this port
  ./uart.py --echo485 /dev/ttyUSB1   also echo RS-485 on a second adapter (test 4 of 14_cmd_test)
  ./uart.py --sim                    simulated board with 14_cmd_test, bench page http://127.0.0.1:8091/
  ./uart.py --list                   show the adapters

It reconnects after the adapter was unplugged. Everything received is saved in build/logs/.
"""
import argparse
import os
import pathlib
import select
import subprocess
import sys
import termios
import threading
import time
import tty

HERE = pathlib.Path(__file__).resolve().parent


def build_sim():
    out, app, cmd = HERE / "build/sim14", HERE / "13_test_app", HERE / "14_cmd_test"
    out.mkdir(parents=True, exist_ok=True)
    subprocess.run(["make", "-s", "-C", app / "sim", f"OUT={out}", f"{out}/control_page.h"], check=True)
    sources = [cmd / "main.c", cmd / "sim/key_sim.c", app / "sim/hal_sim.c", app / "src/w5500.c", app / "src/text.c"]
    subprocess.run(["gcc", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    "-fno-sanitize-recover=all", f"-I{app}/src", f"-I{out}", *sources, "-o", out / "cmd_sim"], check=True)
    return out / "cmd_sim"


def adapters():
    from serial.tools import list_ports
    return sorted((p.device, p.description) for p in list_ports.comports() if p.vid is not None)


def echo485(name):
    import serial
    try:
        with serial.Serial(name, 9600, timeout=0.01, exclusive=True) as port:
            frame = b""
            while True:
                data = port.read(64)
                frame += data
                if frame and not data:  # 10 ms of silence ends the frame
                    port.write(frame)
                    frame = b""
    except OSError as error:
        print(f"\n[uart] RS-485 echo stopped: {error}")


def talk(source, send, log):
    """Copy the board to the screen and the log, and every key to the board, until the connection ends."""
    keyboard = sys.stdin.fileno()
    while True:
        ready = select.select([source, keyboard], [], [])[0]
        if source in ready:
            data = os.read(source, 4096)
            if not data:
                return
            text = data.decode("ascii", "replace").replace("\r", "")
            sys.stdout.write(text)
            sys.stdout.flush()
            log.write(text)
            log.flush()
        if keyboard in ready:
            key = os.read(keyboard, 1)
            if not key:
                raise KeyboardInterrupt
            send(key)


def simulate(log):
    board = subprocess.Popen([build_sim(), "8090", "8091"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0)
    try:
        talk(board.stdout.fileno(), board.stdin.write, log)
    finally:
        board.terminate()


def connect(name, baud, log):
    import serial
    while True:
        try:
            with serial.Serial(name, baud, timeout=0, exclusive=True) as port:
                print(f"[uart] {name} {baud} 8N1, Ctrl+C to exit. No answer? Press RESET, or check J4 and J2.")
                port.write(b"h")  # 14_cmd_test shows its menu
                talk(port.fileno(), port.write, log)
        except (OSError, termios.error) as error:
            if os.path.exists(name):
                sys.exit(f"[uart] cannot use {name}: {error}")
        print(f"\n[uart] {name} is gone, waiting for it...")
        while not os.path.exists(name):
            time.sleep(0.3)
        time.sleep(0.5)  # udev sets the permissions a moment later


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("port", nargs="?")
    parser.add_argument("--baud", type=int, default=19200)
    parser.add_argument("--echo485", metavar="PORT")
    parser.add_argument("--sim", action="store_true")
    parser.add_argument("--list", action="store_true")
    args = parser.parse_args()
    if args.list:
        print("\n".join(f"{device}  {text}" for device, text in adapters()) or "No USB-UART adapter found")
        return
    if not args.sim and not args.port:
        found = [device for device, _ in adapters() if device != args.echo485]
        if len(found) != 1:
            sys.exit(f"[uart] found {len(found)} USB-UART adapters {found}: give the port, for example ./uart.py /dev/ttyUSB0")
        args.port = found[0]
    if not sys.stdin.isatty():
        sys.exit("[uart] run this in a terminal")
    if args.echo485:
        threading.Thread(target=echo485, args=(args.echo485,), daemon=True).start()
    logs = HERE / "build/logs"
    logs.mkdir(parents=True, exist_ok=True)
    path = logs / time.strftime("uart_%Y%m%d_%H%M%S.txt")
    saved = termios.tcgetattr(sys.stdin)
    try:
        with open(path, "w") as log:
            tty.setcbreak(sys.stdin)
            simulate(log) if args.sim else connect(args.port, args.baud, log)
    except KeyboardInterrupt:
        pass
    finally:
        termios.tcsetattr(sys.stdin, termios.TCSADRAIN, saved)
        print(f"\n[uart] log: {path}")


if __name__ == "__main__":
    main()
