#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""The server the package network sandbox test talks to.

It gives good answers and broken ones: a chunked body, a broken chunk, one
whose end lacks a carriage return, a body that arrives piece by piece, one
that is too large and one framed in two ways. It logs every request with its
headers and body, so the test can tell that what the sandbox refused never
arrived. With --cert and --key it speaks TLS.
"""

import argparse
import http.server
import signal
import ssl
import sys
import time

LARGE_BODY = 2 * 1024 * 1024
DRIP_SECONDS = 0.3
BODY = b'{"ok":true}'
PIECES = (b'{"ok":', b"true}")


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, _format, *_args):
        return

    def start(self, status, *headers):
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        for name, value in headers:
            self.send_header(name, value)
        self.send_header("Connection", "close")
        self.end_headers()

    def reply(self, body, status=200, *headers):
        self.start(status, ("Content-Length", str(len(body))), *headers)
        self.wfile.write(body)

    def chunked(self, pieces, end=b"0\r\n\r\n", delay=0):
        self.start(200, ("Transfer-Encoding", "chunked"))
        for piece in pieces:
            self.wfile.write(b"%x\r\n%s\r\n" % (len(piece), piece))
            time.sleep(delay)
        self.wfile.write(end)

    def record(self):
        body = self.rfile.read(int(self.headers.get("Content-Length") or 0))
        with open(self.server.log_path, "a", encoding="utf-8") as log:
            log.write(f"{self.command} {self.path}\n")
            for name, value in self.headers.items():
                log.write(f"header {name}: {value}\n")
            if body:
                log.write(f"body {body.decode('utf-8', 'replace')}\n")

    def do_GET(self):
        self.record()
        if self.path == "/ok":
            self.reply(BODY)
        elif self.path == "/chunked":
            self.chunked(PIECES)
        elif self.path == "/badchunk":
            self.chunked(PIECES, end=b"zz\r\n")
        elif self.path == "/badcrlf":
            self.chunked(PIECES, end=b"0\r\n\n")
        elif self.path == "/drip":
            # Every piece is in time, the whole body is not.
            self.chunked([b"x"] * 10, delay=DRIP_SECONDS)
        elif self.path == "/toolarge":
            self.reply(b"x" * LARGE_BODY)
        elif self.path == "/clte":
            self.reply(BODY, 200, ("Transfer-Encoding", "gzip"))
        else:
            self.reply(b'{"ok":false}', 404)

    def do_POST(self):
        self.record()
        if self.path == "/post":
            self.reply(BODY)
        else:
            self.reply(b'{"ok":false}', 404)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--log", required=True)
    parser.add_argument("--cert", help="the certificate of a TLS endpoint")
    parser.add_argument("--key", help="the key of a TLS endpoint")
    args = parser.parse_args()
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    server.log_path = args.log
    if args.cert and args.key:
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(args.cert, args.key)
        server.socket = context.wrap_socket(server.socket, server_side=True)
    signal.signal(signal.SIGTERM, lambda *_args: sys.exit(0))
    print(f"port {server.server_address[1]}", flush=True)
    server.serve_forever()


if __name__ == "__main__":
    main()
