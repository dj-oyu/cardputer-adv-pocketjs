"""Run one UTF-8 JavaScript file on an armed Cardputer ADV over local USB."""
import argparse
from pathlib import Path
import secrets
import struct
import sys
import time
import zlib

from kobako_bridge import Reader, encode

NS = ord('P')
BEGIN, DATA, RUN, ACK = 1, 2, 3, 0x80
CHUNK, LIMIT = 96, 8192
ERRORS = {
    1: 'Not armed. At idle HOME press physical Ctrl+G.',
    2: 'Invalid or incomplete upload.',
    3: 'Device busy. The script was not started by this request.',
    4: 'Not enough device memory.',
    5: 'JavaScript did not start. See device output above.',
}


def upload(port, source, log=print, timeout=5, session=None):
    if not 0 < len(source) <= LIMIT or b'\0' in source:
        raise ValueError(f'Source must be 1–{LIMIT} bytes without NUL.')
    source.decode('utf-8')
    session = (secrets.randbelow(0xffffffff) + 1) if session is None else session
    reader = Reader(NS)

    def exchange(kind, offset, data=b''):
        wire = encode(kind, session, offset, data, namespace=NS)
        if port.write(wire) != len(wire):
            raise OSError('Incomplete USB write. No automatic retry.')
        port.flush()
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            for event, value in reader.feed(port.read(256)):
                if event == 'log':
                    log(value)
                if event != 'frame':
                    continue
                reply, sid, off, payload = value
                if (reply, sid, off) != (ACK, session, offset):
                    continue
                if len(payload) != 2:
                    raise RuntimeError('Bad USB acknowledgement.')
                if payload[1] != kind:
                    continue
                if payload[0]:
                    raise RuntimeError(ERRORS.get(payload[0], f'Device returned status {payload[0]}.'))
                return
        msg = ('Check the LCD or serial log before retrying: the script may have started.'
               if kind == RUN else 'Check the dev firmware and physical Ctrl+G on HOME.')
        raise RuntimeError(f'USB acknowledgement timed out. {msg}')

    exchange(BEGIN, 0, struct.pack('<II', len(source), zlib.crc32(source)))
    for offset in range(0, len(source), CHUNK):
        exchange(DATA, offset, source[offset:offset + CHUNK])
    exchange(RUN, len(source))
    return reader


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', required=True, help='e.g. COM3')
    parser.add_argument('--watch', type=float, default=0, metavar='SECONDS',
                        help='also show device logs after the launch acknowledgement')
    parser.add_argument('source', type=Path)
    args = parser.parse_args()
    if not 0 <= args.watch <= 120:
        parser.error('--watch must be 0–120 seconds')
    try:
        # Bound the read before opening the serial port.
        with args.source.open('rb') as stream:
            data = stream.read(LIMIT + 1)
        if not 0 < len(data) <= LIMIT or b'\0' in data:
            raise ValueError(f'Source must be 1–{LIMIT} bytes without NUL.')
        data.decode('utf-8')
        try:
            import serial
        except ImportError:
            raise RuntimeError('pyserial is missing. Use the ESP-IDF Python environment.') from None
        # Do not assert modem-control lines (some USB serial adapters use these to reset).
        port = serial.Serial(baudrate=115200, timeout=0.05, write_timeout=5)
        port.dtr = port.rts = False
        port.port = args.port
        with port:
            reader = upload(port, data)
            print(f'Cardputer acknowledged launch ({len(data)} bytes); verify the LCD for visual scripts.')
            end = time.monotonic() + args.watch
            while time.monotonic() < end:
                for event, value in reader.feed(port.read(256)):
                    if event == 'log':
                        print(value)
        return 0
    except (OSError, ValueError, RuntimeError) as exc:
        print(f'kobako_run: {exc}', file=sys.stderr)
        return 1


if __name__ == '__main__':
    raise SystemExit(main())
