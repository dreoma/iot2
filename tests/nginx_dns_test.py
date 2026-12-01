"""Exercise the real Nginx configuration with TLS and a changing local DNS answer.

No Docker, third-party Python modules, insecure TLS or real recipients required.
"""
import argparse
import contextlib
import http.server
import json
from pathlib import Path
import socket
import socketserver
import ssl
import struct
import subprocess
import tempfile
import threading
import time
import urllib.error
import urllib.request


def substitute(text, old, new):
    if text.count(old) != 1:
        raise ValueError(f"Nginx fixture drift: expected one {old!r}")
    return text.replace(old, new)


class Backend(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_GET(self):
        if self.path != "/health?probe=1":
            self.send_error(404)
            return
        body = self.server.identity.encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        if self.path != "/telemetry" or self.headers.get("Authorization") != "Bearer test-device":
            self.send_error(400)
            return
        self.send_response(201)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


class Dns(socketserver.BaseRequestHandler):
    def handle(self):
        packet, sock = self.request
        if len(packet) < 17:
            return
        # This fixture answers a single A question. IPv6 lookup is disabled in Nginx.
        end = 12
        while end < len(packet) and packet[end]:
            end += packet[end] + 1
        if end + 5 > len(packet):
            return
        question = packet[12:end + 5]
        kind, _ = struct.unpack("!HH", packet[end + 1:end + 5])
        with self.server.state_lock:
            address = self.server.address
            self.server.lookups += 1
        answer = b""
        if kind == 1:
            answer = struct.pack("!HHHLH", 0xC00C, 1, 1, 1, 4) + socket.inet_aton(address)
        response = struct.pack("!HHHHHH", struct.unpack("!H", packet[:2])[0],
                               0x8180, 1, bool(answer), 0, 0) + question + answer
        sock.sendto(response, self.client_address)


@contextlib.contextmanager
def serve(server):
    worker = threading.Thread(target=server.serve_forever, daemon=True)
    worker.start()
    try:
        yield server
    finally:
        server.shutdown()
        server.server_close()
        worker.join(timeout=3)


def check(args, configuration):
    first = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Backend)
    first.identity = "backend-a"
    second = http.server.ThreadingHTTPServer(("127.0.0.2", first.server_port), Backend)
    second.identity = "backend-b"
    dns = socketserver.UDPServer(("127.0.0.1", 0), Dns)
    dns.address = "127.0.0.1"
    dns.state_lock = threading.Lock()
    dns.lookups = 0
    with serve(first), serve(second), serve(dns), tempfile.TemporaryDirectory(prefix="iot-nginx-") as temporary:
        root = Path(temporary)
        with socket.socket() as reserve:
            reserve.bind(("127.0.0.1", 0))
            port = reserve.getsockname()[1]
        text = configuration.read_text()
        for old, new in (
            ("listen 8443 ssl;", f"listen 127.0.0.1:{port} ssl;"),
            ("/etc/nginx/certs/server.crt", str(args.cert.resolve())),
            ("/etc/nginx/certs/server.key", str(args.key.resolve())),
            ("resolver 127.0.0.11 valid=10s ipv6=off;",
             f"resolver 127.0.0.1:{dns.server_address[1]} valid=1s ipv6=off;"),
            ("set $core_backend http://iot-core:8080;",
             f"set $core_backend http://iot-core.test:{first.server_port};"),
            ("set $adapter_ingress http://http-adapter:8081/telemetry;",
             f"set $adapter_ingress http://http-adapter.test:{first.server_port}/telemetry;"),
        ):
            text = substitute(text, old, new)
        paths = "\n".join(f"{name}_temp_path {root / name};" for name in
                          ("client_body", "proxy", "fastcgi", "uwsgi", "scgi"))
        config = root / "nginx.conf"
        config.write_text(f"pid {root / 'nginx.pid'};\nerror_log {root / 'error.log'} warn;\n"
                          f"events {{ worker_connections 64; }}\nhttp {{ access_log off;\n{paths}\n{text}\n}}\n")
        command = [args.nginx, "-p", str(root) + "/", "-c", str(config), "-e", "stderr"]
        subprocess.run(command + ["-t"], check=True, timeout=5, capture_output=True)
        context = ssl.create_default_context(cafile=str(args.ca))
        context.verify_flags |= ssl.VERIFY_X509_STRICT
        opener = urllib.request.build_opener(urllib.request.ProxyHandler({}),
                                             urllib.request.HTTPSHandler(context=context))

        def wait_for(expected):
            deadline = time.monotonic() + 6
            last_error = "no response"
            while time.monotonic() < deadline:
                if process.poll() is not None:
                    raise RuntimeError("Nginx exited unexpectedly")
                try:
                    with opener.open(f"https://127.0.0.1:{port}/health?probe=1", timeout=1) as response:
                        if response.status == 200 and response.read().decode() == expected:
                            return
                except (OSError, urllib.error.URLError) as error:
                    last_error = str(error)
                time.sleep(0.05)
            errors = (root / "error.log").read_text()
            raise AssertionError(f"Nginx did not reach {expected}; DNS lookups={dns.lookups}; "
                                 f"last error={last_error}; Nginx log={errors}")

        process = subprocess.Popen(command + ["-g", "daemon off;"],
                                   stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        try:
            wait_for("backend-a")
            sample = {"device_id": 1, "data": {"temperature": 22.5}}
            post = urllib.request.Request(
                f"https://127.0.0.1:{port}/ingest/telemetry",
                data=json.dumps(sample).encode(), headers={
                    "Authorization": "Bearer test-device", "Content-Type": "application/json",
                },
            )
            with opener.open(post, timeout=3) as response:
                assert response.status == 201 and json.load(response) == sample
            with dns.state_lock:
                dns.address = "127.0.0.2"
            wait_for("backend-b")  # The same Nginx master must pick up the changed IP.
            with dns.state_lock:
                assert dns.lookups >= 2, "DNS was not refreshed"
        finally:
            process.terminate()
            try:
                process.communicate(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.communicate(timeout=3)
        errors = (root / "error.log").read_text()
        if "[emerg]" in errors or "[crit]" in errors or "[alert]" in errors:
            raise AssertionError(errors)
    print(f"PASS: {configuration.name}: verified TLS and backend IP refresh without Nginx restart")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--nginx", default="nginx")
    parser.add_argument("--ca", type=Path, required=True)
    parser.add_argument("--cert", type=Path, required=True)
    parser.add_argument("--key", type=Path, required=True)
    options = parser.parse_args()
    project = Path(__file__).resolve().parents[1]
    for source in (project / "nginx/core-tls.conf", project / "tests/nginx.conf"):
        check(options, source)
