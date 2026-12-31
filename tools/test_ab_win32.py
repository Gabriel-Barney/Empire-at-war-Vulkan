"""Synthetic checks for the A/B desktop adapter. No game or display required."""

import os
import struct
import sys
import unittest
import zlib

import ab_win32 as desktop


class DesktopTests(unittest.TestCase):
    def test_png_converts_bgrx_to_rgb_in_scan_order(self):
        # Two rows, including padding bytes which should never become alpha.
        pixels = bytes.fromhex("0000ff00 00ff00ff ff00007f 00ffff00")
        png = desktop.png((-2, 3, 0, 5), pixels)
        self.assertEqual(png[:8], b"\x89PNG\r\n\x1a\n")
        offset = 8
        chunks = {}
        while offset < len(png):
            size, name = struct.unpack_from(">I4s", png, offset)
            data = png[offset + 8:offset + 8 + size]
            crc, = struct.unpack_from(">I", png, offset + 8 + size)
            self.assertEqual(crc, zlib.crc32(name + data))
            chunks[name] = data
            offset += size + 12
        self.assertEqual(list(chunks), [b"IHDR", b"IDAT", b"IEND"])
        self.assertEqual(struct.unpack(">IIBBBBB", chunks[b"IHDR"]), (2, 2, 8, 2, 0, 0, 0))
        self.assertEqual(zlib.decompress(chunks[b"IDAT"]), bytes.fromhex("00 ff0000 00ff00 00 0000ff ffff00"))

    def test_process_arguments_match_the_interpreter(self):
        self.assertEqual(desktop.command_args(os.getpid())[1:], sys.orig_argv[1:])

    def test_wait_exit_waits_for_real_process_and_checks_identity(self):
        import subprocess
        import time

        proc = subprocess.Popen(
            [sys.executable, "-I", "-c", "import sys; sys.stdin.read()"],
            stdin=subprocess.PIPE,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            creationflags=subprocess.CREATE_NO_WINDOW,
        )
        try:
            ident = desktop.identity(proc.pid)
            self.assertIsNotNone(ident)
            self.assertFalse(desktop.wait_exit(proc.pid, ident, 0.02))
            started = time.monotonic()
            self.assertTrue(desktop.wait_exit(proc.pid, (ident[0], ident[1] + 1), 5))
            self.assertLess(time.monotonic() - started, 1.0)
            proc.stdin.close()
            started = time.monotonic()
            self.assertTrue(desktop.wait_exit(proc.pid, ident, 5))
            self.assertLess(time.monotonic() - started, 2.0)
        finally:
            if proc.poll() is None:
                proc.terminate()
            proc.wait(timeout=5)
        self.assertTrue(desktop.wait_exit(proc.pid, ident, 5))
