#!/usr/bin/env python3
"""Echo RS-485 frames for the RS-485 test:  python3 echo485.py /dev/ttyUSB1   (needs pyserial)"""
import sys

import serial

with serial.Serial(sys.argv[1], 9600, timeout=0.01) as port:
    print("Echo 9600 8N1, Ctrl+C to stop")
    frame = b""
    while True:
        data = port.read(64)
        frame += data
        if frame and not data:  # 10 ms of silence ends the frame
            port.write(frame)
            print(frame.decode(errors="replace").rstrip(), flush=True)
            frame = b""
