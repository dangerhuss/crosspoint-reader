#!/usr/bin/env python3
"""Control a CrossPoint development build over its native USB serial port."""

import argparse
import json
import re
import secrets
import sys
import time
import zlib
from pathlib import Path

import serial


def serial_lines(port, deadline):
    pending = b""
    discard = False
    while time.monotonic() < deadline:
        chunk = port.read_until(b"\n", size=256)
        pending += chunk
        discard |= len(pending) > 512
        if discard:
            pending = b""
        if not chunk.endswith(b"\n"):
            continue
        if not discard:
            yield pending.strip()
        discard = False
        pending = b""


def capture_screenshot(port, deadline, response_prefix):
    prefix = response_prefix.encode("ascii")
    for line in serial_lines(port, deadline):
        if not line.startswith(prefix):
            continue
        reply = line.removeprefix(prefix)
        if reply.startswith(b"ERROR "):
            sys.exit(reply.removeprefix(b"ERROR ").decode("utf-8", errors="replace"))
        header = re.fullmatch(rb"FRAME ([0-9]{1,7}) ([0-9a-f]{8})", reply)
        if not header or not 0 < int(header[1]) <= 1024 * 1024:
            sys.exit("Invalid screenshot header")
        remaining = int(header[1])
        frame = bytearray()
        while remaining and time.monotonic() < deadline:
            chunk = port.read(min(remaining, 4096))
            frame.extend(chunk)
            remaining -= len(chunk)
        if remaining or next(serial_lines(port, deadline), b"") != prefix + b"FRAME_END":
            sys.exit("Incomplete USB screenshot")
        if zlib.crc32(frame) != int(header[2], 16):
            sys.exit("USB screenshot checksum mismatch")
        return frame
    sys.exit("No screenshot response. Check the port and wait for the reader to finish drawing.")


def encode_pbm(frame, panel_size, rotate):
    width, height = panel_size
    stride = (width + 7) // 8
    if width <= 0 or height <= 0 or stride * height != len(frame):
        sys.exit("Panel dimensions do not match the screenshot")

    out_width, out_height = (height, width) if rotate in (90, 270) else (width, height)
    out_stride = (out_width + 7) // 8
    raster = bytearray(out_stride * out_height)
    for y in range(height):
        for x in range(width):
            if frame[y * stride + x // 8] & (0x80 >> (x % 8)):
                continue  # PBM represents black with a set bit.
            if rotate == 90:
                out_x, out_y = height - 1 - y, x
            elif rotate == 180:
                out_x, out_y = width - 1 - x, height - 1 - y
            elif rotate == 270:
                out_x, out_y = y, width - 1 - x
            else:
                out_x, out_y = x, y
            raster[out_y * out_stride + out_x // 8] |= 0x80 >> (out_x % 8)
    return f"P4\n{out_width} {out_height}\n".encode("ascii") + raster


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", help="USB serial device, e.g. /dev/cu.usbmodem2101")
    subcommands = parser.add_subparsers(dest="action", required=True)
    for action in ("get", "resume", "next", "previous"):
        subcommands.add_parser(action)
    key = subcommands.add_parser("key", help="send one navigation click")
    key.add_argument("button", choices=("up", "down", "left", "right", "confirm", "back"))
    screenshot = subcommands.add_parser("screenshot", help="capture the reader framebuffer")
    screenshot.add_argument("output", type=Path)
    screenshot.add_argument("--panel-size", type=int, nargs=2, metavar=("WIDTH", "HEIGHT"),
                            help="save a PBM using native panel dimensions, otherwise save raw framebuffer bytes")
    screenshot.add_argument("--rotate", type=int, choices=(0, 90, 180, 270), default=0,
                            help="rotate PBM output clockwise")
    settings = subcommands.add_parser("set")
    settings.add_argument("--orientation", type=int, choices=range(4), required=True,
                          help="3 selects landscape with the bottom edge on the right")
    settings.add_argument("--sleep-screen", type=int, choices=range(9), required=True,
                          help="6 selects Quick Resume")
    settings.add_argument("--quick-resume-on-timeout", type=int, choices=(0, 1), required=True,
                          help="1 enables Quick Resume when the idle timer sleeps the reader")
    args = parser.parse_args()
    if args.action == "screenshot" and args.rotate and not args.panel_size:
        parser.error("--rotate requires --panel-size")

    request = secrets.token_hex(4)
    command = f"CMD:READER:{request} {args.action.upper()}"
    response_prefix = f"USB_READER:{request} "
    if args.action == "set":
        command += f" {args.orientation}:{args.sleep_screen}:{args.quick_resume_on_timeout}"
    elif args.action == "key":
        command += f" {args.button.upper()}"
    elif args.action == "screenshot":
        command = f"CMD:READER:{request} FRAME"
    try:
        with serial.Serial(args.port, 115200, timeout=0.2, write_timeout=1, exclusive=True) as port:
            port.reset_input_buffer()
            port.write((command + "\n").encode("ascii"))
            deadline = time.monotonic() + 10
            if args.action == "screenshot":
                frame = capture_screenshot(port, deadline, response_prefix)
                if args.panel_size:
                    frame = encode_pbm(frame, args.panel_size, args.rotate)
                args.output.write_bytes(frame)
                return
            for raw_line in serial_lines(port, deadline):
                line = raw_line.decode("utf-8", errors="replace")
                if not line.startswith(response_prefix):
                    continue
                reply = line.removeprefix(response_prefix)
                if reply.startswith("ERROR "):
                    sys.exit(reply.removeprefix("ERROR "))
                if args.action == "key":
                    if reply == "OK key":
                        print(args.button)
                        return
                elif args.action in ("resume", "next", "previous"):
                    expected = "resume requested" if args.action == "resume" else args.action
                    if reply == f"OK {expected}":
                        print(expected)
                        return
                elif reply.startswith("SETTINGS "):
                    orientation, sleep_screen, quick_resume = map(int, reply.split()[1:])
                    if args.action == "set" and (orientation, sleep_screen, quick_resume) != (
                        args.orientation, args.sleep_screen, args.quick_resume_on_timeout
                    ):
                        sys.exit("Reader acknowledged different settings")
                    print(json.dumps({
                        "orientation": orientation,
                        "sleepScreen": sleep_screen,
                        "quickResumeSleepScreen": quick_resume,
                    }))
                    return
    except OSError as error:
        sys.exit(str(error))
    sys.exit("No USB reader response. Check the port and the reader's development build.")


if __name__ == "__main__":
    main()
