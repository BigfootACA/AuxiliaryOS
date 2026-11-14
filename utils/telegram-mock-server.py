#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""A mock Telegram Bot API server for the package regression.

The good token answers with two chats and takes a message back. The hostile
token answers with a document nested deeper than the reader of the package
accepts, so the package has to refuse it instead of walking into it.

The server also answers the calls the security test makes: a chunked body, a
broken chunk, one whose last piece ends with a line feed alone, a body that
arrives piece by piece, one that is too large and one that names two ways of
framing the same body. Every request is written to the log with its
headers, so a test can see that no header the package tried to smuggle ever
arrived and that a request the sandbox had to refuse never arrived at all.

With --cert and --key the server speaks TLS, which the test uses to try a
certificate the guest does not trust and a name that does not match.
"""

import argparse
import http.server
import json
import signal
import ssl
import sys
import time


GOOD_TOKEN = "TESTTOKEN"
HOSTILE_TOKEN = "HOSTILETOKEN"
BIG_TOKEN = "BIGTOKEN"
HOSTILE_DEPTH = 40
LARGE_BODY = 2 * 1024 * 1024
DRIP_SECONDS = 0.3
# A string of escapes: it decodes to more bytes than it takes in the text,
# so a reader that counts the pieces of the string lets it through.
BIG_ESCAPES = 43000


def updates():
    return {
        "ok": True,
        "result": [
            {"update_id": 1, "message": {
                "message_id": 1,
                "chat": {"id": 100, "type": "private", "first_name": "Alice"},
                "text": "hello bot",
            }},
            {"update_id": 2, "message": {
                "message_id": 2,
                "chat": {"id": 200, "type": "private", "first_name": "Bob"},
                "text": "are you there",
            }},
        ],
    }


def sent():
    return {"ok": True, "result": {
        "message_id": 3, "chat": {"id": 100}, "text": "ack",
    }}


def big():
    text = "\\u0800" * BIG_ESCAPES
    return (
        '{"ok":true,"result":[{"update_id":1,"message":{"message_id":1,'
        '"chat":{"id":300,"type":"private","first_name":"Carol"},'
        '"text":"' + text + '"}}]}'
    )


def hostile():
    value = 1
    for _ in range(HOSTILE_DEPTH):
        value = [value]
    return {"ok": True, "result": value}


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, _format, *_args):
        return

    def reply(self, body, status=200):
        if isinstance(body, str):
            body = body.encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)

    def framed(self, body, encoding):
        """An answer that names two ways of framing one body."""
        if isinstance(body, str):
            body = body.encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Transfer-Encoding", encoding)
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)

    def chunked(self, pieces, broken=False, bare=False, delay=0):
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Transfer-Encoding", "chunked")
        self.send_header("Connection", "close")
        self.end_headers()
        for piece in pieces:
            self.wfile.write(f"{len(piece):x}\r\n".encode())
            self.wfile.write(piece)
            self.wfile.write(b"\r\n")
            if delay:
                time.sleep(delay)
        if broken:
            self.wfile.write(b"zz\r\n")
        elif bare:
            # The last piece ends with a line feed alone.
            self.wfile.write(b"0\r\n\n")
        else:
            self.wfile.write(b"0\r\n\r\n")

    def record(self, method):
        length = int(self.headers.get("Content-Length") or 0)
        body = self.rfile.read(length) if length else b""
        with open(self.server.log_path, "a", encoding="utf-8") as log:
            log.write(f"{method} {self.path}\n")
            for name, value in self.headers.items():
                log.write(f"header {name}: {value}\n")
            if body:
                log.write(f"body {body.decode('utf-8', 'replace')}\n")
        return body

    def do_GET(self):
        self.record("GET")
        path = self.path.split("?", 1)[0]
        if path == f"/bot{GOOD_TOKEN}/getUpdates":
            self.reply(json.dumps(updates()))
            return
        if path == f"/bot{HOSTILE_TOKEN}/getUpdates":
            self.reply(json.dumps(hostile()))
            return
        if path == f"/bot{BIG_TOKEN}/getUpdates":
            self.reply(big())
            return
        if path == "/chunked":
            self.chunked([b'{"ok":', b"true}"])
            return
        if path == "/badchunk":
            self.chunked([b'{"ok":', b"true}"], broken=True)
            return
        if path == "/badcrlf":
            self.chunked([b'{"ok":', b"true}"], bare=True)
            return
        if path == "/drip":
            # A body that arrives piece by piece: a client that waits for
            # every piece on its own keeps the request alive for good.
            self.chunked([b"x"] * 10, delay=DRIP_SECONDS)
            return
        if path == "/toolarge":
            self.reply(b"x" * LARGE_BODY)
            return
        if path == "/clte":
            # A length and an encoding for the same body: the client has
            # to refuse the answer instead of guessing which one it is.
            self.framed(b'{"ok":true}', "gzip")
            return
        self.reply(json.dumps({"ok": False, "description": "not found"}), 404)

    def do_POST(self):
        self.record("POST")
        path = self.path.split("?", 1)[0]
        if path == f"/bot{GOOD_TOKEN}/sendMessage":
            self.reply(json.dumps(sent()))
            return
        self.reply(json.dumps({"ok": False, "description": "not found"}), 404)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=0,
                        help="the port to listen on, zero picks a free one")
    parser.add_argument("--log", required=True)
    parser.add_argument("--cert", help="the certificate of a TLS endpoint")
    parser.add_argument("--key", help="the key of a TLS endpoint")
    args = parser.parse_args()
    server = http.server.ThreadingHTTPServer(("127.0.0.1", args.port), Handler)
    server.log_path = args.log
    if args.cert and args.key:
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(args.cert, args.key)
        server.socket = context.wrap_socket(server.socket, server_side=True)
    signal.signal(signal.SIGTERM, lambda *_args: sys.exit(0))
    scheme = "https" if args.cert else "http"
    print(f"listening on {scheme}://127.0.0.1:{server.server_address[1]}", flush=True)
    server.serve_forever()


if __name__ == "__main__":
    main()
