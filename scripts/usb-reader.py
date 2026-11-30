#!/usr/bin/env python3
"""Control a CrossPoint development build over its native USB serial port."""

import argparse
import json
import secrets
import sys
import time

import serial


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", help="USB serial device, e.g. /dev/cu.usbmodem2101")
    subcommands = parser.add_subparsers(dest="action", required=True)
    for action in ("get", "resume", "next", "previous"):
        subcommands.add_parser(action)
    settings = subcommands.add_parser("set")
    settings.add_argument("--orientation", type=int, choices=range(4), required=True,
                          help="3 selects landscape with the bottom edge on the right")
    settings.add_argument("--sleep-screen", type=int, choices=range(9), required=True,
                          help="6 selects Quick Resume")
    settings.add_argument("--quick-resume-on-timeout", type=int, choices=(0, 1), required=True,
                          help="1 enables Quick Resume when the idle timer sleeps the reader")
    args = parser.parse_args()

    request = secrets.token_hex(4)
    command = f"CMD:READER:{request} {args.action.upper()}"
    response_prefix = f"USB_READER:{request} "
    if args.action == "set":
        command += f" {args.orientation}:{args.sleep_screen}:{args.quick_resume_on_timeout}"
    try:
        with serial.Serial(args.port, 115200, timeout=0.2, write_timeout=1, exclusive=True) as port:
            port.reset_input_buffer()
            port.write((command + "\n").encode("ascii"))
            deadline = time.monotonic() + 10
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
                if discard:
                    discard = False
                    continue
                line = pending.decode("utf-8", errors="replace").strip()
                pending = b""
                if not line.startswith(response_prefix):
                    continue
                reply = line.removeprefix(response_prefix)
                if reply.startswith("ERROR "):
                    sys.exit(reply.removeprefix("ERROR "))
                if args.action in ("resume", "next", "previous"):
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
    except serial.SerialException as error:
        sys.exit(str(error))
    sys.exit("No USB reader response. Check the port and the reader's development build.")


if __name__ == "__main__":
    main()
