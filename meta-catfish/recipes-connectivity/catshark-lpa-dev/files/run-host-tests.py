#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compile and test the bridge modules without accessing Binder or a modem."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("--cc", default="gcc")
parser.add_argument("--curl-include", type=Path)
parser.add_argument("--curl-link", default="-lcurl")
parser.add_argument("--openssl-command", default='["openssl"]', help="JSON argv array")
args = parser.parse_args()
source = Path(__file__).resolve().parent
openssl = json.loads(args.openssl_command)
if not isinstance(openssl, list) or not openssl or not all(isinstance(x, str) for x in openssl):
    parser.error("--openssl-command must be a nonempty JSON string array")
with tempfile.TemporaryDirectory(prefix="lpa-host-tests-") as directory:
    library = Path(directory) / "bridge.so"
    command = [args.cc, "-shared", "-fPIC", "-Wall", "-Wextra", "-Werror"]
    if args.curl_include:
        command += ["-I", str(args.curl_include)]
    subprocess.run(command + [str(source / "lpa-http.c"), str(source / "lpa-wire.c"), str(source / "lpa-download.c"),
                             args.curl_link, "-o", str(library)], check=True)
    result = subprocess.run(["python3", str(source / "test_bridge.py"), "-v"], timeout=120, env={
        **os.environ, "LPA_TEST_LIBRARY": str(library), "LPA_OPENSSL": json.dumps(openssl)})
    if result.returncode:
        raise SystemExit(result.returncode)
    result = subprocess.run(["python3", str(source / "test_download.py"), "-v"], timeout=120, env={
        **os.environ, "LPA_TEST_LIBRARY": str(library)})
    raise SystemExit(result.returncode)
