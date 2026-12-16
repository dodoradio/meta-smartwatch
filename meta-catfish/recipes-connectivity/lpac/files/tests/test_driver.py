#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compile production driver against deterministic Binder/GLib boundary fakes.

Requires Python 3 and GCC; no watch, GLib installation or carrier is contacted.
The fakes exercise control flow and wire validation, not the real Binder ABI.
"""
import argparse
import os
from pathlib import Path
import resource
import subprocess
import tempfile


def build(compiler, tests, source, output, sanitize=False):
    command = [compiler, "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-Wall", "-Wextra", "-Werror",
               "-I", str(tests / "include"), "-I", str(tests.parent),
               '-DCATSHARK_SOURCE="' + str(source) + '"',
               str(tests / "test_driver.c"), "-o", str(output)]
    if sanitize:
        command += ["-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    subprocess.run(command, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    parser.add_argument("--mutation-check", action="store_true",
                        help="also require deliberate regressions to fail")
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    tests = Path(__file__).resolve().parent
    source = tests.parent / "catshark.c"
    original = source.read_text()
    with tempfile.TemporaryDirectory(prefix="catshark-driver-tests-") as directory:
        temporary = Path(directory)
        executable = temporary / "driver-tests"
        build(args.cc, tests, source, executable, args.sanitize)
        subprocess.run([str(executable)], check=True)
        if args.mutation_check:
            mutations = {
                "ignore response serial": (" || info->serial != state.serial", ""),
                "trust an unrelated child buffer": ("buffer->data == string->data.str && ", ""),
                "include NUL in HIDL length": ("apdu.data.len = data_length * 2;", "apdu.data.len = data_length * 2 + 1;"),
                "close another client's channel": ("if (channel == state.channel) close_channel();", "if (channel != 0) close_channel();"),
                "report timeout as success": ("fail(-ETIMEDOUT);", "fail(0);"),
                "supply AID during split allocation": ('split ? "" : hex', 'hex'),
                "accept failed SELECT status": ('if (state.sw1 != 0x90 || state.sw2 != 0) goto select_failed;', 'if (0) goto select_failed;'),
                "unbound GET RESPONSE count": ('state.sw1 == 0x61 && rounds++ < 4', 'state.sw1 == 0x61 && rounds++ < 5'),
                "accept wrong basic EID TLV tag": ('memcmp(payload, (uint8_t[]){0xbf,0x3e,0x12,0x5a,0x10}, 5)', '0'),
                "accept nondecimal basic EID": ('if ((payload[i] >> 4) > 9 || (payload[i] & 15) > 9) goto done;', 'if (0) goto done;'),
            }
            for index, (name, (before, after)) in enumerate(mutations.items()):
                if original.count(before) != 1:
                    raise RuntimeError("mutation no longer matches one source location: " + name)
                mutant = temporary / ("mutant-" + str(index) + ".c")
                mutant.write_text(original.replace(before, after, 1))
                build(args.cc, tests, mutant, executable, args.sanitize)
                result = subprocess.run([str(executable)], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                if result.returncode == 0:
                    raise RuntimeError("test failed to catch regression: " + name)
                print("mutation caught: " + name, flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
