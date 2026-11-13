#!/usr/bin/env python3
"""HTTP and HTTPS endpoints for the QEMU network regression."""

import argparse
import http.server
import signal
import ssl
import sys
import threading
import time


PAYLOAD = b"AuxiliaryOS HTTPS regression payload\n"


def port_number(value: str) -> int:
    try:
        port = int(value)
    except ValueError as error:
        raise argparse.ArgumentTypeError("must be an integer") from error
    if not 1 <= port <= 65535:
        raise argparse.ArgumentTypeError("must be in the range 1..65535")
    return port


class RegressionHandler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    ca_certificate = b""
    iperf_public_key = b""
    https_port = 0
    host_epoch_source = staticmethod(lambda: int(time.time()))
    host_request_epoch_source = staticmethod(lambda: int(time.time()))
    host_epoch_records = ""
    host_epoch_lock = threading.Lock()

    def log_message(self, _format: str, *_args) -> None:
        return

    def send_bytes(self, content: bytes, content_type: str) -> None:
        self.send_response(200)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(content)))
        self.send_header("Connection", "close")
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(content)

    def handle_request(self) -> None:
        path = self.path.split("?", 1)[0]
        if path == "/ca.pem":
            self.send_bytes(self.ca_certificate, "application/x-pem-file")
            return
        if path == "/host-epoch":
            request_epoch = self.host_request_epoch_source()
            host_epoch = self.host_epoch_source()
            try:
                with self.host_epoch_lock:
                    with open(self.host_epoch_records, "a", encoding="ascii") as records:
                        records.write(f"{request_epoch}\n")
            except OSError as error:
                print(
                    f"network HTTP server: clock record failed: {error}",
                    file=sys.stderr,
                    flush=True,
                )
                self.send_error(500)
                return
            content = f"{host_epoch}\n".encode("ascii")
            self.send_bytes(content, "text/plain")
            return
        if path == "/iperf-public.pem":
            self.send_bytes(self.iperf_public_key, "application/x-pem-file")
            return
        if path == "/payload":
            self.send_bytes(PAYLOAD, "text/plain")
            return
        if path == "/redirect":
            self.send_response(302)
            self.send_header(
                "Location", f"https://10.0.2.2:{self.https_port}/chunked"
            )
            self.send_header("Content-Length", "0")
            self.send_header("Connection", "close")
            self.end_headers()
            return
        if path == "/chunked":
            self.send_response(200)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Transfer-Encoding", "chunked")
            self.send_header("Connection", "close")
            self.end_headers()
            if self.command != "HEAD":
                for chunk in (PAYLOAD[:11], PAYLOAD[11:23], PAYLOAD[23:]):
                    self.wfile.write(f"{len(chunk):x}\r\n".encode("ascii"))
                    self.wfile.write(chunk + b"\r\n")
                self.wfile.write(b"0\r\nX-Test-Trailer: complete\r\n\r\n")
            return
        self.send_response(404)
        self.send_header("Content-Length", "0")
        self.send_header("Connection", "close")
        self.end_headers()

    def do_GET(self) -> None:
        self.handle_request()

    def do_HEAD(self) -> None:
        self.handle_request()


class RegressionServer(http.server.ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--http-port", type=port_number, required=True)
    parser.add_argument("--https-port", type=port_number, required=True)
    parser.add_argument("--certificate", required=True)
    parser.add_argument("--key", required=True)
    parser.add_argument("--ca-certificate", required=True)
    parser.add_argument("--iperf-public-key", required=True)
    parser.add_argument("--clock-records", required=True)
    args = parser.parse_args()

    try:
        with open(args.ca_certificate, "rb") as source:
            RegressionHandler.ca_certificate = source.read()
        with open(args.iperf_public_key, "rb") as source:
            RegressionHandler.iperf_public_key = source.read()
        RegressionHandler.https_port = args.https_port
        RegressionHandler.host_epoch_records = args.clock_records
        httpd = RegressionServer(("127.0.0.1", args.http_port), RegressionHandler)
        httpsd = RegressionServer(("127.0.0.1", args.https_port), RegressionHandler)
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.minimum_version = ssl.TLSVersion.TLSv1_2
        context.load_cert_chain(args.certificate, args.key)
        httpsd.socket = context.wrap_socket(httpsd.socket, server_side=True)
    except (OSError, ssl.SSLError) as error:
        print(f"network HTTP server: setup failed: {error}", file=sys.stderr, flush=True)
        return 1

    stopping = threading.Event()
    signal.signal(signal.SIGINT, lambda _signum, _frame: stopping.set())
    signal.signal(signal.SIGTERM, lambda _signum, _frame: stopping.set())
    threads = [
        threading.Thread(target=httpd.serve_forever, name="http"),
        threading.Thread(target=httpsd.serve_forever, name="https"),
    ]
    for thread in threads:
        thread.start()
    print("network HTTP servers ready", flush=True)
    stopping.wait()
    httpd.shutdown()
    httpsd.shutdown()
    httpd.server_close()
    httpsd.server_close()
    for thread in threads:
        thread.join()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
