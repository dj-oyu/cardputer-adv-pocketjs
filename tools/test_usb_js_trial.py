"""Use the host CLI against the real C upload state machine, with fake serial."""
import ctypes as c
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
import zlib

from kobako_bridge import Reader, encode
from kobako_run import ACK, BEGIN, DATA, NS, RUN, upload

ROOT = Path(__file__).resolve().parents[1]


class State(c.Structure):
    _fields_ = [('source', c.c_void_p), ('size', c.c_size_t), ('used', c.c_size_t),
                ('session', c.c_uint32), ('crc', c.c_uint32), ('deadline', c.c_uint64)]


class Device:
    def __init__(self, lib, arm=True, log=b''):
        self.lib, self.state, self.now = lib, State(), 10
        self.commands, self.runs, self.reader = [], [], Reader(NS)
        self.rx = bytearray(log)
        if arm:
            lib.usb_js_trial_arm(c.byref(self.state), self.now)

    def write(self, wire):
        self.commands.append(wire)
        for event, value in self.reader.feed(wire):
            if event != 'frame':
                continue
            kind, sid, off, payload = value
            body = struct.pack('<BBHII', 1, kind, len(payload), sid, off) + payload
            source, size = c.c_void_p(), c.c_size_t()
            status = self.lib.usb_js_trial_handle(c.byref(self.state), self.now,
                                                  body, len(body), c.byref(source), c.byref(size))
            if source:
                self.runs.append(c.string_at(source, size.value))
                self.lib.trial_test_free(source)
            self.rx.extend(encode(ACK, sid, off, bytes([status, kind]), namespace=NS))
        return len(wire)

    def flush(self):
        pass

    def read(self, _):
        data = bytes(self.rx[:13])
        del self.rx[:13]
        return data

    def frame(self, kind, off, data=b'', sid=7):
        self.write(encode(kind, sid, off, data, namespace=NS))
        out = Reader(NS).feed(self.rx)
        self.rx.clear()
        return out[-1][1][3][0]

    def close(self):
        self.lib.usb_js_trial_close(c.byref(self.state))


class TrialTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        root = Path(cls.temp.name)
        glue = root / 'glue.c'
        glue.write_text('#include <stdlib.h>\nvoid trial_test_free(void *p){free(p);}\n')
        dest = root / 'trial.so'
        subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                        '-shared', '-fPIC', '-O2', ROOT / 'main/kobako/usb_js_trial.c',
                        glue, '-o', dest], check=True)
        cls.lib = c.CDLL(str(dest))
        ptr = c.POINTER(State)
        cls.lib.usb_js_trial_arm.argtypes = [ptr, c.c_uint64]
        cls.lib.usb_js_trial_arm.restype = None
        cls.lib.usb_js_trial_close.argtypes = [ptr]
        cls.lib.usb_js_trial_close.restype = None
        cls.lib.usb_js_trial_handle.argtypes = [
            ptr, c.c_uint64, c.c_char_p, c.c_size_t, c.POINTER(c.c_void_p), c.POINTER(c.c_size_t)]
        cls.lib.usb_js_trial_handle.restype = c.c_uint8
        cls.lib.trial_test_free.argtypes = [c.c_void_p]
        cls.lib.trial_test_free.restype = None

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def device(self, **kwargs):
        dev = Device(self.lib, **kwargs)
        self.addCleanup(dev.close)
        return dev

    def test_two_edit_run_roundtrips_and_logs(self):
        dev = self.device(log=b'device log\n')
        logs = []
        one = "console.log('こんにちは A');\n".encode() + b' ' * 200
        two = one.replace(b'A', b'B')
        upload(dev, one, logs.append, session=9)
        upload(dev, two, logs.append, session=10)
        self.assertEqual(dev.runs, [one, two])
        self.assertEqual(logs, ['device log'])
        self.assertFalse(dev.state.source)

    def test_disarmed_and_expired(self):
        dev = self.device(arm=False)
        with self.assertRaisesRegex(RuntimeError, 'Not armed'):
            upload(dev, b'x', session=3)
        self.lib.usb_js_trial_arm(c.byref(dev.state), dev.now)
        self.assertEqual(dev.frame(BEGIN, 0, struct.pack('<II', 9, 9)), 0)
        dev.now += 90000
        self.assertEqual(dev.frame(DATA, 0, b'x'), 1)
        self.assertFalse(dev.state.source)
        self.assertEqual(dev.runs, [])

    def test_incomplete_wrong_offset_wrong_session_crc_and_replay(self):
        dev = self.device()
        code = b'12'
        header = struct.pack('<II', len(code), zlib.crc32(code))
        self.assertEqual(dev.frame(BEGIN, 0, header), 0)
        self.assertEqual(dev.frame(DATA, 0, b'1', sid=8), 2)
        self.assertEqual(dev.frame(DATA, 1, b'1'), 2)
        self.assertEqual(dev.frame(DATA, 0, b'1'), 0)
        self.assertEqual(dev.frame(RUN, 1), 2)
        self.assertEqual(dev.frame(DATA, 1, b'3'), 0)
        self.assertEqual(dev.frame(RUN, 2), 2)
        self.assertFalse(dev.state.source)
        self.assertEqual(dev.runs, [])
        upload(dev, code, session=7)
        self.assertEqual(dev.frame(RUN, 2), 2)
        self.assertEqual(dev.runs, [code])

    def test_validation_before_any_write_and_wire_crc(self):
        dev = self.device()
        for data in (b'', b'x' * 8193, b'\0', b'\xff'):
            with self.assertRaises(ValueError):
                upload(dev, data)
        self.assertEqual(dev.commands, [])
        valid = encode(BEGIN, 7, 0, b'x' * 8, namespace=NS)
        altered = valid[:-2] + bytes([ord('0') if valid[-2] != ord('0') else ord('1')]) + b'\n'
        dev.write(altered)
        self.assertFalse(dev.state.source)
        self.assertFalse(dev.rx)

    def test_no_retry_on_lost_run_ack(self):
        dev = self.device()
        write = dev.write
        def drop_run_ack(wire):
            result = write(wire)
            if dev.runs:
                dev.rx.clear()
            return result
        dev.write = drop_run_ack
        with self.assertRaisesRegex(RuntimeError, 'may have started'):
            upload(dev, b'123', timeout=0.01, session=7)
        self.assertEqual(len(dev.commands), 3)
        self.assertEqual(dev.runs, [b'123'])


if __name__ == '__main__':
    unittest.main()
