#!/usr/bin/env python3
"""Local-only adapter concurrency regression; no real Core or external messages."""
import argparse
import concurrent.futures
import http.server
import json
import os
from pathlib import Path
import socket
import ssl
import subprocess
import tempfile
import threading
import time
import urllib.error
import urllib.request


def free_port():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--adapter", required=True)
    parser.add_argument("--ca", required=True)
    parser.add_argument("--cert", required=True)
    parser.add_argument("--key", required=True)
    args = parser.parse_args()
    lock = threading.Lock()
    active = peak = 0

    class Backend(http.server.BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            nonlocal active, peak
            self.rfile.read(int(self.headers["Content-Length"]))
            with lock:
                active += 1
                peak = max(peak, active)
            time.sleep(0.7)
            with lock:
                active -= 1
            self.send_response(201)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(b'{"stored":true}')))
            self.end_headers()
            self.wfile.write(b'{"stored":true}')

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Backend)
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(args.cert, args.key)
    server.socket = context.wrap_socket(server.socket, server_side=True)
    server_thread = threading.Thread(target=server.serve_forever, daemon=True)
    server_thread.start()
    process = None
    try:
        with tempfile.TemporaryDirectory(prefix="iot-adapter-backpressure-") as temp:
            port = free_port()
            config = Path(temp) / "adapter.json"
            config.write_text(json.dumps({
                "listeners": [{"address": "127.0.0.1", "port": port}],
                "app": {"threads_num": 2, "client_max_body_size": "1M"},
            }))
            env = dict(os.environ, ADAPTER_CONFIG_FILE=str(config),
                       CORE_URL=f"https://127.0.0.1:{server.server_port}",
                       CORE_CA_FILE=str(Path(args.ca).resolve()),
                       TRAFFIC_KEY_HEX="01" * 32)
            # Never collect or print payloads, headers, or secrets from a service log.
            process = subprocess.Popen([str(Path(args.adapter).resolve())], env=env,
                                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))

            def post(body, token=True):
                headers = {"Content-Type": "application/json"}
                if token:
                    headers["Authorization"] = "Bearer " + "a" * 64
                request = urllib.request.Request(f"http://127.0.0.1:{port}/telemetry",
                                                 data=body, headers=headers)
                try:
                    with opener.open(request, timeout=15) as response:
                        response.read()
                        return response.status
                except urllib.error.HTTPError as error:
                    error.read()
                    return error.code

            deadline = time.monotonic() + 10
            while True:
                try:
                    assert post(b"{}", False) == 400
                    break
                except OSError:
                    if process.poll() is not None or time.monotonic() > deadline:
                        raise RuntimeError("adapter did not start")
                    time.sleep(0.05)
            barrier = threading.Barrier(65)
            body = b'{"device_id":1,"data":{"temperature":23.5,"humidity":48.2}}'

            def load():
                barrier.wait(timeout=10)
                return post(body)

            with concurrent.futures.ThreadPoolExecutor(max_workers=64) as executor:
                futures = [executor.submit(load) for _ in range(64)]
                barrier.wait(timeout=10)
                deadline = time.monotonic() + 3
                while True:
                    with lock:
                        busy = active >= 4
                    if busy:
                        break
                    if time.monotonic() > deadline:
                        raise AssertionError("forwarding never started")
                    time.sleep(0.01)
                started = time.monotonic()
                assert post(body, False) == 401
                elapsed = time.monotonic() - started
                assert elapsed < 0.6, f"HTTP thread blocked for {elapsed:.3f}s"
                results = [future.result() for future in futures]
            assert set(results) <= {201, 429}, results
            assert 201 in results and 429 in results, "overload was not exercised"
            assert peak == 4, f"unexpected Core concurrency: {peak}"
            process.terminate()
            assert process.wait(timeout=10) == 0
            print(f"PASS: peak={peak}, accepted={results.count(201)}, "
                  f"limited={results.count(429)}, HTTP response={elapsed:.3f}s, clean shutdown")
    finally:
        if process and process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
        server.shutdown()
        server.server_close()
        server_thread.join(timeout=3)


if __name__ == "__main__":
    main()
