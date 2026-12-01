#!/usr/bin/env python3
"""Forward newline-delimited JSON from an Arduino serial port to the adapter."""

import argparse
import json
import os
import re
import urllib.error
import urllib.request

import serial


def serial_lines(port):
    pending = bytearray()
    oversized = False
    while True:
        chunk = port.readline(4097)
        if not chunk:
            continue
        if not oversized:
            pending.extend(chunk)
            if len(pending) > 4096:
                pending.clear()
                oversized = True
                print("Oversized serial line skipped", flush=True)
        if chunk.endswith(b"\n"):
            if not oversized:
                yield bytes(pending)
                pending.clear()
            oversized = False


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", required=True, help="USB serial port, e.g. COM7 or /dev/ttyUSB0")
    parser.add_argument("--device-id", type=int, required=True)
    parser.add_argument("--url", default="http://127.0.0.1:8081/telemetry")
    parser.add_argument("--baud", type=int, default=9600)
    args = parser.parse_args()
    if args.device_id <= 0:
        parser.error("--device-id must be positive")
    device_token = os.environ.get("IOT_DEVICE_TOKEN", "")
    if not re.fullmatch(r"[0-9a-f]{64}", device_token):
        parser.error("IOT_DEVICE_TOKEN must be set to a 64-character lowercase hex device token")

    with serial.Serial(args.port, args.baud, timeout=2) as port:
        for raw in serial_lines(port):
            try:
                data = json.loads(raw.decode("utf-8"))
                if not isinstance(data, dict):
                    raise ValueError("Arduino payload must be a JSON object")
                body = json.dumps(
                    {"device_id": args.device_id, "data": data}, allow_nan=False
                ).encode("utf-8")
            except ValueError:
                print("Invalid serial JSON skipped", flush=True)
                continue

            try:
                request = urllib.request.Request(
                    args.url, data=body, headers={
                        "Content-Type": "application/json",
                        "Authorization": f"Bearer {device_token}",
                    }
                )
                with urllib.request.urlopen(request, timeout=10) as response:
                    response.read()
            except urllib.error.HTTPError as error:
                print(f"Server rejected measurement: HTTP {error.code}", flush=True)
            except (urllib.error.URLError, TimeoutError):
                # Example is best-effort: no implicit replay of POST requests.
                print("Server unavailable; measurement was not delivered", flush=True)


if __name__ == "__main__":
    main()
