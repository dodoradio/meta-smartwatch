#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""HTTPS peer for catshark-lpa-mock; accepts synthetic data only."""
import argparse
import http.server
import ssl

class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass
    def do_POST(self):
        try:
            length = int(self.headers.get("Content-Length", "-1"))
        except ValueError:
            length = -1
        if length != len(b"request\0bytes"):
            self.send_error(400)
            return
        if self.rfile.read(length) != b"request\0bytes" or self.headers.get("X-Test") != "valid":
            self.send_error(400)
            return
        code = 500 if self.path == "/error" else 302 if self.path == "/redirect" else 200
        body = b"reply\0bytes"
        self.send_response(code)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("X-Reply", "retained")
        if code == 302:
            self.send_header("Location", "/ok")
        self.end_headers()
        self.wfile.write(body)
        print(f"synthetic exchange status={code}", flush=True)

parser = argparse.ArgumentParser()
parser.add_argument("--bind", default="127.0.0.1")
parser.add_argument("--port", type=int, default=8443)
parser.add_argument("--cert", required=True)
parser.add_argument("--key", required=True)
args = parser.parse_args()
server = http.server.ThreadingHTTPServer((args.bind, args.port), Handler)
context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
context.load_cert_chain(args.cert, args.key)
server.socket = context.wrap_socket(server.socket, server_side=True)
print("Synthetic HTTPS mock ready", flush=True)
try:
    server.serve_forever()
except KeyboardInterrupt:
    pass
finally:
    server.server_close()
