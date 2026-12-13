#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Download lifecycle and private input tests; no modem or carrier contacted."""
import ctypes as C
import os
from pathlib import Path
import tempfile
import unittest

QUERY, ADD, ASK, CONSENT, DONE, FAILED = 1, 2, 4, 8, 16, 32
class Download(C.Structure):
    _fields_ = [(name, C.c_int) for name in ("phase", "add_pending", "add_accepted",
                "installed", "asking", "consent_pending", "declined")] + [
                (name, C.c_int32) for name in ("next_token", "query_token", "add_token", "consent_token")] + [
                (name, C.c_uint32) for name in ("baseline", "profiles", "policy")]
class Progress(C.Structure):
    _fields_ = [("status", C.c_uint32), ("cause", C.c_uint32), ("progress", C.c_int32),
                ("policy", C.c_uint32), ("consent", C.c_uint8), ("pad", C.c_uint8 * 3)]
lib = C.CDLL(os.environ["LPA_TEST_LIBRARY"])
lib.lpa_download_start.argtypes = [C.POINTER(Download)]
lib.lpa_download_response.argtypes = [C.POINTER(Download), C.c_int32, C.c_uint32, C.c_uint32, C.c_uint32]
lib.lpa_download_progress.argtypes = [C.POINTER(Download), C.POINTER(Progress)]
lib.lpa_download_answer.argtypes = [C.POINTER(Download), C.c_int]
lib.lpa_download_verify.argtypes = [C.POINTER(Download), C.c_int]
lib.lpa_code_read.argtypes = [C.c_char_p]
lib.lpa_code_read.restype = C.c_void_p
lib.lpa_code_free.argtypes = [C.c_void_p]

class LifecycleTests(unittest.TestCase):
    def setUp(self):
        self.state = Download()
        self.assertEqual(lib.lpa_download_start(C.byref(self.state)), QUERY)
    def response(self, token, event, result=0, profiles=0):
        return lib.lpa_download_response(C.byref(self.state), token, event, result, profiles)
    def begin(self, baseline=0):
        self.assertEqual(self.response(self.state.query_token, 6, profiles=baseline), ADD)
    def accepted(self):
        self.assertEqual(self.response(self.state.add_token, 1), 0)
    def progress(self, status, percent=0, policy=0, consent=0, cause=0):
        return lib.lpa_download_progress(C.byref(self.state), C.byref(Progress(status, cause, percent, policy, consent)))
    def answer(self, yes):
        return lib.lpa_download_answer(C.byref(self.state), yes)
    def verify(self, idle=1):
        return lib.lpa_download_verify(C.byref(self.state), idle)
    def test_acceptance_is_not_completion(self):
        self.begin(); self.accepted()
        self.assertEqual(self.verify(), 0)
    def test_installation_is_not_acceptance(self):
        self.begin()
        self.assertEqual(self.progress(4, 100), 0)
        self.assertEqual(self.verify(), 0)
        self.accepted()
        self.assertEqual(self.verify(), QUERY)
    def test_complete_download_requires_inventory_increase(self):
        self.begin(2); self.accepted()
        self.assertEqual(self.progress(2, 25), 0)
        self.assertEqual(self.progress(3, 75), 0)
        self.assertEqual(self.progress(4, 100), 0)
        self.assertEqual(self.verify(), QUERY)
        self.assertEqual(self.response(self.state.query_token, 6, profiles=3), DONE)
    def test_incorrect_inventory(self):
        for count in (0, 1, 2):
            self.setUp(); self.begin(2); self.accepted(); self.progress(4, 100)
            self.assertEqual(self.verify(), QUERY)
            self.assertEqual(self.response(self.state.query_token, 6, profiles=count), FAILED)
    def test_http_ack_must_finish_before_verification(self):
        self.begin(); self.accepted(); self.progress(4, 100)
        self.assertEqual(self.verify(idle=0), 0)
        self.assertEqual(self.verify(idle=1), QUERY)
    def test_consent_never_implicitly_approves(self):
        self.begin(); self.accepted()
        self.assertEqual(self.progress(5, policy=3, consent=1), ASK)
        self.assertTrue(self.state.asking)
        self.assertFalse(self.state.consent_pending)
        self.progress(4, 100)
        self.assertEqual(self.verify(), 0)
    def test_explicit_approval_and_response_are_required(self):
        self.begin(); self.accepted(); self.progress(5, policy=3, consent=1)
        self.assertEqual(self.answer(1), CONSENT)
        self.assertFalse(self.state.declined)
        self.progress(4, 100)
        self.assertEqual(self.verify(), 0)
        self.assertEqual(self.response(self.state.consent_token, 9), 0)
        self.assertEqual(self.verify(), QUERY)
    def test_decline_cannot_succeed(self):
        self.begin(); self.accepted(); self.progress(5, consent=1)
        self.assertEqual(self.answer(0), CONSENT)
        self.assertTrue(self.state.declined)
        self.assertEqual(self.response(self.state.consent_token, 9), FAILED)
        self.assertEqual(self.verify(), 0)
    def test_consent_request_is_asked_even_without_flag(self):
        self.begin()
        self.assertEqual(self.progress(5, consent=0), ASK)
    def test_unrequested_consent_is_rejected(self):
        self.begin()
        self.assertEqual(self.answer(1), FAILED)
    def test_duplicate_consent_is_rejected(self):
        self.begin(); self.progress(5, consent=1); self.answer(1)
        self.assertEqual(self.answer(1), FAILED)
    def test_duplicate_prompt_is_rejected(self):
        self.begin(); self.progress(5, consent=1)
        self.assertEqual(self.progress(5, consent=1), FAILED)
    def test_unknown_policy_fails_before_prompt(self):
        self.begin()
        self.assertEqual(self.progress(5, policy=8, consent=1), FAILED)
    def test_wrong_response_token(self):
        self.assertEqual(self.response(self.state.query_token+1, 6), FAILED)
    def test_wrong_response_event(self):
        self.assertEqual(self.response(self.state.query_token, 1), FAILED)
    def test_duplicate_add_response(self):
        self.begin(); self.accepted()
        self.assertEqual(self.response(self.state.add_token, 1), FAILED)
    def test_failed_add_and_confirmation_required(self):
        for result in (1, 2):
            self.setUp(); self.begin()
            self.assertEqual(self.response(self.state.add_token, 1, result), FAILED)
            self.assertEqual(self.verify(), 0)
    def test_failed_consent_response(self):
        self.begin(); self.progress(5, consent=1); self.answer(1)
        self.assertEqual(self.response(self.state.consent_token, 9, 1), FAILED)
    def test_progress_error_aborts(self):
        self.begin()
        self.assertEqual(self.progress(1, cause=3), FAILED)
    def test_invalid_progress(self):
        for status, percent, cause in ((9, 0, 0), (2, -1, 0), (2, 101, 0), (2, 10, 5)):
            self.setUp(); self.begin()
            self.assertEqual(self.progress(status, percent, cause=cause), FAILED)
    def test_progress_before_download_aborts(self):
        self.assertEqual(self.progress(2, 10), FAILED)
    def test_consent_tokens_are_separate_from_add_and_query(self):
        baseline_token = self.state.query_token
        self.begin(); self.progress(5, consent=1); self.answer(1)
        self.assertEqual(len({baseline_token, self.state.add_token, self.state.consent_token}), 3)

class CodeFileTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.path = Path(self.tmp.name) / "code"
    def tearDown(self):
        self.tmp.cleanup()
    def read(self, payload, mode=0o600):
        self.path.write_bytes(payload); self.path.chmod(mode)
        ptr = lib.lpa_code_read(os.fsencode(self.path))
        if not ptr: return None
        try: return C.string_at(ptr)
        finally: lib.lpa_code_free(ptr)
    def test_private_code(self):
        self.assertEqual(self.read(b"mock-activation"), b"mock-activation")
    def test_single_trailing_newline(self):
        self.assertEqual(self.read(b"mock-activation\n"), b"mock-activation")
    def test_printable_code_is_opaque(self):
        self.assertEqual(self.read(b"mock code$with:punctuation"), b"mock code$with:punctuation")
    def test_vendor_length_boundary(self):
        self.assertEqual(self.read(b"x"*255), b"x"*255)
        self.assertEqual(self.read(b"x"*255+b"\n"), b"x"*255)
        self.assertIsNone(self.read(b"x"*256))
    def test_empty_control_and_binary_rejected(self):
        for payload in (b"", b"\n", b"a\tb", b"a\x00b", b"a\r\n", b"a\xff"):
            self.assertIsNone(self.read(payload))
    def test_group_or_world_access_rejected(self):
        for mode in (0o640, 0o604, 0o644): self.assertIsNone(self.read(b"mock", mode))
    def test_symlink_rejected(self):
        self.read(b"mock")
        link = self.path.with_name("link"); link.symlink_to(self.path)
        self.assertFalse(lib.lpa_code_read(os.fsencode(link)))
    def test_nonregular_file_rejected_without_blocking(self):
        self.assertFalse(lib.lpa_code_read(os.fsencode(self.path.parent)))
        os.mkfifo(self.path, 0o600)
        self.assertFalse(lib.lpa_code_read(os.fsencode(self.path)))

if __name__ == "__main__": unittest.main()
