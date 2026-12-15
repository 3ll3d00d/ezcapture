#!/usr/bin/env python3
"""
Writes 8 channel 16-bit WAV test files for checking that an HDMI capture is bit perfect.

  python3 testsignal.py OUTDIR [--seconds 20] [--rates 48000,96000,192000]

For each rate it writes:

counter_<rate>.wav: every sample can be checked exactly (see check.py). Each value is the channel number in the top
  3 bits and 13 bits of data. Channels 0 and 1 hold the low and high 13 bits of the sample index, so together they
  give the position of every sample. Channel c (2-7) holds (index + c * 1171) mod 8192. Full scale sawtooth: do not
  play it through speakers.

sine_<rate>.wav: a sine on each channel, 100 Hz on channel 0 rising an octave per channel to 12.8 kHz, at -12 dBFS.
  For looking at with a spectrum or listening to.

Both start with 2 s and end with 1 s of silence.
"""
import argparse
import math
import os
import struct
import sys
import wave

CHANNELS = 8
LEAD_IN = 2
TAIL = 1


def counter_frame(n):
    vals = [n & 0x1FFF, (n >> 13) & 0x1FFF] + [(n + c * 1171) & 0x1FFF for c in range(2, CHANNELS)]
    return [(c << 13) | v for c, v in enumerate(vals)]


def write(path, rate, seconds, frame_fn):
    lead, body, tail = LEAD_IN * rate, seconds * rate, TAIL * rate
    silence = bytes(CHANNELS * 2 * rate // 10)
    pack = struct.Struct('<8H').pack
    with wave.open(path, 'wb') as w:
        w.setnchannels(CHANNELS)
        w.setsampwidth(2)
        w.setframerate(rate)
        for _ in range(lead * 10 // rate):
            w.writeframesraw(silence)
        chunk = []
        for n in range(body):
            chunk.append(pack(*frame_fn(n)))
            if len(chunk) == 65536:
                w.writeframesraw(b''.join(chunk))
                chunk = []
        w.writeframesraw(b''.join(chunk))
        for _ in range(tail * 10 // rate):
            w.writeframesraw(silence)
    print(f'{path}: {rate} Hz, {lead + body + tail} frames')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('outdir')
    ap.add_argument('--seconds', type=int, default=20)
    ap.add_argument('--rates', default='48000,96000,192000')
    a = ap.parse_args()
    if a.seconds * 192000 >= 1 << 26:
        sys.exit('too long: the counter covers 2^26 samples')
    os.makedirs(a.outdir, exist_ok=True)
    for rate in (int(r) for r in a.rates.split(',')):
        write(os.path.join(a.outdir, f'counter_{rate}.wav'), rate, a.seconds, counter_frame)
        amp = 0.25 * 32767
        step = [2 * math.pi * 100 * (2 ** c) / rate for c in range(CHANNELS)]
        write(os.path.join(a.outdir, f'sine_{rate}.wav'), rate, a.seconds,
              lambda n: [int(round(amp * math.sin(s * n))) & 0xFFFF for s in step])


if __name__ == '__main__':
    main()
