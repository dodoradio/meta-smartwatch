#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Host tests for the exact C transport and HIDL decoder used by the CLI.
LPA_TEST_LIBRARY must name the compiled shared library. No watch is contacted.
LPA_OPENSSL is a JSON argv array, or defaults to ["openssl"].
"""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import ssl
import subprocess
import tempfile
import threading
import unittest

LIMIT = 1024 * 1024
class Header(C.Structure):
    _fields_ = [("name", C.c_char_p), ("value", C.c_char_p)]
class Request(C.Structure):
    _fields_ = [("token", C.c_int32), ("url", C.c_char_p), ("content_type", C.c_char_p),
                ("body", C.c_void_p), ("size", C.c_size_t), ("header_count", C.c_size_t),
                ("headers", Header * 64)]
class Result(C.Structure):
    _fields_ = [("token", C.c_int32), ("success", C.c_int), ("status", C.c_long),
                ("body", C.c_void_p), ("size", C.c_size_t), ("header_count", C.c_size_t),
                ("headers", Header * 64)]
class Vec(C.Structure):
    _fields_ = [("pointer", C.c_uint64), ("count", C.c_uint32), ("owned", C.c_uint8), ("pad", C.c_uint8 * 3)]
class Wire(C.Structure):
    _fields_ = [("token", C.c_int32), ("payload", Vec), ("content_type", Vec), ("headers", Vec), ("url", Vec)]
READ = C.CFUNCTYPE(C.c_int, C.c_void_p, C.POINTER(C.c_void_p), C.POINTER(C.c_size_t))
lib = C.CDLL(os.environ["LPA_TEST_LIBRARY"])
lib.lpa_http_run.argtypes = [C.POINTER(Request), C.c_char_p, C.c_char_p, C.c_uint, C.POINTER(Result)]
lib.lpa_http_result_clear.argtypes = [C.POINTER(Result)]
lib.lpa_http_decode.argtypes = [READ, C.c_void_p, C.POINTER(Request)]
lib.lpa_http_decode.restype = C.c_int
lib.lpa_http_request_clear.argtypes = [C.POINTER(Request)]
lib.lpa_ack_matches.argtypes = [C.c_int32, C.c_int32, C.c_int32]
lib.lpa_string_decode.argtypes = [READ, C.c_void_p, C.POINTER(Vec)]
lib.lpa_string_decode.restype = C.c_void_p
libc = C.CDLL(None)
libc.free.argtypes = [C.c_void_p]

class Handler(http.server.BaseHTTPRequestHandler):
    calls = []
    def log_message(self, *args): pass
    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        Handler.calls.append((self.path, body, self.headers.get("X-Test")))
        if self.path == "/disconnect":
            self.connection.close()
            return
        if self.path == "/timeout":
            self.server.release.wait(3)
            return
        code = 500 if self.path == "/error" else 302 if self.path == "/redirect" else 200
        payload = b"x" * (LIMIT + 1) if self.path == "/oversize" else b"reply\x00bytes"
        self.send_response(code)
        self.send_header("Content-Length", str(len(payload)))
        self.send_header("X-Reply", "retained")
        if code == 302: self.send_header("Location", "/ok")
        self.end_headers()
        try: self.wfile.write(payload)
        except (BrokenPipeError, ConnectionResetError, ssl.SSLError): pass

class Server(http.server.ThreadingHTTPServer):
    def handle_error(self, request, client_address):
        # Expected peer disconnects during TLS rejection/oversize tests.
        pass

class BridgeTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        root = Path(cls.tmp.name)
        cls.cert, key = root / "cert.pem", root / "key.pem"
        command = json.loads(os.environ.get("LPA_OPENSSL", '["openssl"]'))
        subprocess.run(command + ["req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
            "-subj", "/CN=localhost", "-addext", "subjectAltName=DNS:localhost",
            "-keyout", str(key), "-out", str(cls.cert)], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            env={**os.environ, "OPENSSL_CONF": "/dev/null"})
        cls.server = Server(("127.0.0.1", 0), Handler)
        cls.server.daemon_threads = True
        cls.server.release = threading.Event()
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(cls.cert, key)
        cls.server.socket = context.wrap_socket(cls.server.socket, server_side=True)
        cls.thread = threading.Thread(target=cls.server.serve_forever, daemon=True)
        cls.thread.start()
        cls.base = f"https://localhost:{cls.server.server_port}"
    @classmethod
    def tearDownClass(cls):
        cls.server.release.set()
        cls.server.shutdown(); cls.server.server_close(); cls.thread.join()
        cls.tmp.cleanup()
    def run_http(self, path="/ok", ca=True, host=b"localhost", token=19, url=None, header=b"valid", timeout=2):
        request = Request()
        request.token = token
        request.url = (url or self.base + path).encode()
        request.content_type = b"application/octet-stream"
        body = C.create_string_buffer(b"request\x00bytes")
        request.body = C.addressof(body); request.size = len(body.raw) - 1
        request.header_count = 1; request.headers[0] = Header(b"X-Test", header)
        result = Result()
        lib.lpa_http_run(C.byref(request), host, str(self.cert).encode() if ca else None, timeout, C.byref(result))
        output = (result.token, result.success, result.status,
                  C.string_at(result.body, result.size) if result.body else b"",
                  [(result.headers[i].name, result.headers[i].value) for i in range(result.header_count)])
        lib.lpa_http_result_clear(C.byref(result))
        return output
    def test_binary_roundtrip_and_headers(self):
        token, success, status, body, headers = self.run_http()
        self.assertEqual((token, success, status, body), (19, 1, 200, b"reply\x00bytes"))
        self.assertIn((b"X-Reply", b"retained"), headers)
        self.assertEqual(Handler.calls[-1], ("/ok", b"request\x00bytes", "valid"))
    def test_token_correlation(self):
        for token in (0, -1, 987): self.assertEqual(self.run_http(token=token)[0], token)
        self.assertEqual(lib.lpa_ack_matches(19, 19, 0), 1)
        self.assertEqual(lib.lpa_ack_matches(19, 20, 0), 0)
        self.assertEqual(lib.lpa_ack_matches(19, 19, 1), 0)
    def test_http_failure_discards_payload(self):
        result = self.run_http("/error")
        self.assertEqual(result[1:4], (0, 500, b""))
    def test_no_redirect(self):
        before = len(Handler.calls)
        self.assertEqual(self.run_http("/redirect")[1:4], (0, 302, b""))
        self.assertEqual(len(Handler.calls), before + 1)
    def test_untrusted_certificate(self):
        self.assertEqual(self.run_http(ca=False)[1], 0)
    def test_wrong_hostname(self):
        url = self.base.replace("localhost", "127.0.0.1") + "/ok"
        self.assertEqual(self.run_http(url=url, host=b"127.0.0.1")[1], 0)
    def test_host_allowlist(self):
        before = len(Handler.calls)
        self.assertEqual(self.run_http(host=b"other.invalid")[1], 0)
        self.assertEqual(len(Handler.calls), before)
    def test_reject_plain_http(self):
        self.assertEqual(self.run_http(url=self.base.replace("https:", "http:"))[1], 0)
    def test_reject_credentials_fragment_and_header_injection(self):
        for url in (self.base.replace("//", "//user@") + "/ok", self.base + "/ok#fragment"):
            self.assertEqual(self.run_http(url=url)[1], 0)
        self.assertEqual(self.run_http(header=b"bad\r\nInjected: yes")[1], 0)
    def test_oversize_response(self):
        self.assertEqual(self.run_http("/oversize")[1:4], (0, 0, b""))
    def test_disconnect(self):
        self.assertEqual(self.run_http("/disconnect")[1], 0)
    def test_timeout(self):
        self.assertEqual(self.run_http("/timeout", timeout=1)[1], 0)
    def decode(self, mutate=None):
        payload = C.create_string_buffer(b"mock\x00body")
        content = C.create_string_buffer(b"application/octet-stream")
        url = C.create_string_buffer(b"https://localhost/mock")
        wire = Wire(71, Vec(C.addressof(payload), len(payload.raw)-1),
                    Vec(C.addressof(content), len(content.raw)-1), Vec(),
                    Vec(C.addressof(url), len(url.raw)-1))
        buffers = [(C.addressof(wire), C.sizeof(wire)), (C.addressof(payload), len(payload.raw)-1),
                   (C.addressof(content), len(content.raw)), (C.addressof(url), len(url.raw))]
        if mutate: mutate(wire, buffers)
        queue = iter(buffers)
        @READ
        def read(ctx, address, size):
            try: address[0], size[0] = next(queue); return 1
            except StopIteration: return 0
        request = Request()
        ok = lib.lpa_http_decode(read, None, C.byref(request))
        output = (request.token, C.string_at(request.body, request.size) if request.body else b"")
        lib.lpa_http_request_clear(C.byref(request))
        return ok, output
    def test_decode_binary_callback(self):
        self.assertEqual(self.decode(), (1, (71, b"mock\x00body")))
    def test_decode_truncated_root(self):
        self.assertEqual(self.decode(lambda w,b: b.__setitem__(0, (b[0][0], 1)))[0], 0)
    def test_decode_wrong_child_pointer(self):
        self.assertEqual(self.decode(lambda w,b: setattr(w.payload, "pointer", 1))[0], 0)
    def test_decode_oversized_payload(self):
        self.assertEqual(self.decode(lambda w,b: setattr(w.payload, "count", LIMIT + 1))[0], 0)
    def test_decode_excess_headers(self):
        self.assertEqual(self.decode(lambda w,b: setattr(w.headers, "count", 65))[0], 0)
    def test_decode_missing_string(self):
        self.assertEqual(self.decode(lambda w,b: b.pop())[0], 0)
    def test_decode_bad_string_length(self):
        self.assertEqual(self.decode(lambda w,b: setattr(w.url, "count", 1))[0], 0)
    def test_embedded_header_string_has_no_standalone_descriptor(self):
        value = C.create_string_buffer(b"X-Reply")
        descriptor = Vec(C.addressof(value), len(value.raw)-1)
        queue = iter([(C.addressof(value), len(value.raw))])
        @READ
        def read(ctx, address, size):
            try: address[0], size[0] = next(queue); return 1
            except StopIteration: return 0
        result = lib.lpa_string_decode(read, None, C.byref(descriptor))
        self.assertTrue(result)
        try: self.assertEqual(C.string_at(result), b"X-Reply")
        finally: libc.free(result)
        self.assertIsNone(lib.lpa_string_decode(read, None, C.byref(descriptor)))

if __name__ == "__main__": unittest.main()
