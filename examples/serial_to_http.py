#!/usr/bin/env python3
"""Forward newline-delimited JSON from an Arduino serial port to the adapter."""

import argparse
import json
import os
import re
import urllib.error
import urllib.request

import serial


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", required=True, help="USB serial port, e.g. /dev/ttyUSB0")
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
        while True:
            try:
                raw = port.read_until(b"\n", size=4097)
                if not raw:
                    continue
                if len(raw) > 4096 or not raw.endswith(b"\n"):
                    port.reset_input_buffer()
                    print("Incomplete or oversized serial line skipped", flush=True)
                    continue
                data = json.loads(raw.decode("utf-8"))
                if not isinstance(data, dict):
                    raise ValueError("Arduino payload must be a JSON object")
                body = json.dumps(
                    {"device_id": args.device_id, "data": data}, allow_nan=False
                ).encode("utf-8")
                request = urllib.request.Request(
                    args.url, data=body, headers={
                        "Content-Type": "application/json",
                        "Authorization": f"Bearer {device_token}",
                    }
                )
                with urllib.request.urlopen(request, timeout=10) as response:
                    response.read()
            except (ValueError, UnicodeError):
                print("Invalid serial JSON skipped", flush=True)
            except urllib.error.HTTPError as error:
                print(f"Server rejected measurement: HTTP {error.code}", flush=True)
            except (urllib.error.URLError, TimeoutError):
                # Example is best-effort: no implicit replay of POST requests.
                print("Server unavailable; measurement was not delivered", flush=True)


if __name__ == "__main__":
    main()
