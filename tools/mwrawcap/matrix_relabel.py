#!/usr/bin/env python3
"""
Makes an EZCOO EZ-MX42HAS-ARC send HBR audio on HDMI OUT1 labelled as 8 channel 192 kHz LPCM, with live register writes
over its serial port. Nothing is written to flash: a power cycle of the matrix clears everything.

  matrix_relabel.py PORT status            read the audio registers, change nothing
  matrix_relabel.py PORT probe             set 2264 bit 6 once and time how long the firmware leaves it set
  matrix_relabel.py PORT apply [SECONDS]   relabel, then keep setting 2264 bit 6 for SECONDS (default 60)
  matrix_relabel.py PORT undo              put the labels back as they were before apply

The output is full scale noise while relabelled: mute anything that could play it.

Needs pyserial. The bridge image has it, so on the Docker host, with the bridge stopped:
  docker run --rm -i --device "$P" --entrypoint python3 -v "$PWD:/w" "$I" /w/matrix_relabel.py "$P" status

Register meanings come from disassembling the matrix firmware (V1.04), there is no datasheet.
"""
import json
import os
import re
import sys
import time

DEV = 'B0'
STATE = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'matrix_relabel_saved.json')
HBR_TYPE = 0x60
# the only registers this script ever writes
WRITABLE = {0x5000, 0x5015, 0x5018, 0x5260, 0x5261, 0x5264, 0x2264}


class Matrix:
    def __init__(self, port):
        import serial
        self.s = serial.Serial(port, 57600, bytesize=8, parity='N', stopbits=1, timeout=0.005, exclusive=True)
        self.s.reset_input_buffer()

    def _send(self, line):
        self.s.reset_input_buffer()
        self.s.write(line.encode() + b'\r\n')

    def read(self, reg, n=1):
        want = re.compile(rb'Offset\[%04X\][^\r\n]*?Data:((?:\s*[0-9A-Fa-f]{2}\b){%d})' % (reg, n))
        for _ in range(3):
            self._send(f'RED {DEV} {reg:04X} {n:X}')
            buf, end = b'', time.monotonic() + 0.5
            while time.monotonic() < end:
                buf += self.s.read(256)
                m = want.search(buf)
                if m:
                    return bytes.fromhex(m[1].decode())
        raise SystemExit(f'no valid reply to a read of {reg:04X}, last reply: {buf!r}')

    def write(self, reg, val):
        if reg not in WRITABLE:
            raise ValueError(f'{reg:04X} is not a register this script may write')
        self._send(f'WRT {DEV} {reg:04X} {val:02X}')
        # the reply's format does not matter, only that it has finished
        end, quiet = time.monotonic() + 0.3, None
        while time.monotonic() < end:
            if self.s.read(256):
                quiet = time.monotonic() + 0.01
            elif quiet and time.monotonic() > quiet:
                return


def snapshot(m):
    r = {'2219': m.read(0x2219), '2264': m.read(0x2264), '5000': m.read(0x5000), '5005': m.read(0x5005, 3),
         '5015': m.read(0x5015, 6), '525D': m.read(0x525D, 14)}
    for k, v in r.items():
        print(f'  {k} = {v.hex(" ").upper()}')
    hbr_in = bool(r['2219'][0] & 0x20)
    out = r['5000'][0] & 0xE0
    print(f'  input: {"HBR" if hbr_in else "not HBR"}, output: '
          f'{ {0: "LPCM", HBR_TYPE: "HBR"}.get(out, "type %d" % (out >> 5)) }, '
          f'2264 bit 6: {r["2264"][0] >> 6 & 1}')
    return r, hbr_in


def labels(r):
    """The register values for 8 channel 192 kHz LPCM, from the current ones."""
    info = bytearray(r['525D'])
    info[4] = (info[4] & ~0x07) | 0x07  # CC: 8 channels
    info[7] = 0x13  # CA: 7.1
    info[3] = 0
    info[3] = -sum(info) & 0xFF
    return [(0x5015, r['5015'][0] & ~0x02), (0x5018, (r['5015'][3] & 0xF0) | 0x0E), (0x5261, info[4]),
            (0x5260, info[3]), (0x5264, info[7]), (0x5000, r['5000'][0] & 0x1F)]


def current(r):
    return [(0x5000, r['5000'][0]), (0x5015, r['5015'][0]), (0x5018, r['5015'][3]), (0x5261, r['525D'][4]),
            (0x5260, r['525D'][3]), (0x5264, r['525D'][7])]


def apply(m, seconds):
    r, hbr_in = snapshot(m)
    if not hbr_in:
        raise SystemExit('HBR is not arriving on the input, nothing changed')
    if r['5000'][0] & 0xE0 == HBR_TYPE:
        with open(STATE, 'w') as f:
            json.dump(current(r), f)
        print('original values saved for undo')
    elif not os.path.exists(STATE):
        raise SystemExit('the output is not sending HBR and there are no saved values, nothing changed')
    want = labels(r)
    for reg, val in want:
        m.write(reg, val)
    bad = [f'{reg:04X}={m.read(reg).hex()}' for reg, val in want if m.read(reg)[0] != val]
    print('relabelled' + (f', but these did not hold: {bad}' if bad else ', all values read back correctly'))

    print(f'holding 2264 bit 6 for {seconds} s, start the capture now (Ctrl-C to stop)')
    start = report = time.monotonic()
    tries = held = total_tries = total_held = 0
    try:
        while time.monotonic() - start < seconds:
            m.write(0x2264, m.read(0x2264)[0] | 0x40)
            tries += 1
            held += m.read(0x2264)[0] >> 6 & 1
            if time.monotonic() - report >= 5:
                print(f'  {time.monotonic() - start:5.1f} s: {tries} writes, still set at {held} of {tries} reads, '
                      f'5000 = {m.read(0x5000).hex()}')
                total_tries, total_held = total_tries + tries, total_held + held
                tries = held = 0
                report = time.monotonic()
    except KeyboardInterrupt:
        pass
    total_tries, total_held = total_tries + tries, total_held + held
    print(f'stopped: set at {total_held} of {total_tries} reads. The labels are still changed: run undo')
    snapshot(m)


def probe(m, rounds=10):
    if not snapshot(m)[1]:
        raise SystemExit('HBR is not arriving on the input, nothing changed')
    for i in range(rounds):
        m.write(0x2264, m.read(0x2264)[0] | 0x40)
        t0, reads = time.monotonic(), 0
        while time.monotonic() - t0 < 3:
            reads += 1
            if not m.read(0x2264)[0] & 0x40:
                print(f'  round {i + 1}: cleared by read {reads}, {(time.monotonic() - t0) * 1000:.0f} ms after the write')
                break
        else:
            print(f'  round {i + 1}: still set after 3 s')


def undo(m):
    if not os.path.exists(STATE):
        raise SystemExit('no saved values: power-cycle the matrix instead')
    if not m.read(0x2219)[0] & 0x20:
        raise SystemExit('HBR is not arriving now, so the saved values would be wrong: power-cycle the matrix instead')
    with open(STATE) as f:
        for reg, val in json.load(f):
            m.write(reg, val)
    os.remove(STATE)
    snapshot(m)


def main():
    if len(sys.argv) < 3 or sys.argv[2] not in ('status', 'probe', 'apply', 'undo'):
        raise SystemExit(__doc__)
    m = Matrix(sys.argv[1])
    cmd = sys.argv[2]
    if cmd == 'status':
        snapshot(m)
    elif cmd == 'probe':
        probe(m)
    elif cmd == 'apply':
        apply(m, float(sys.argv[3]) if len(sys.argv) > 3 else 60)
    else:
        undo(m)


if __name__ == '__main__':
    main()
