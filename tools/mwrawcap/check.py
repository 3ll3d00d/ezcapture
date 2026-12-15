#!/usr/bin/env python3
"""
Checks a capture of counter_<rate>.wav (from testsignal.py) for bit perfect delivery.

  python3 check.py CAPTURE.raw [--rate 96000]

CAPTURE.raw is mwrawcap output, or a RECORD_RAW file from the filter: frames of 192 samples x 8 little endian 32-bit
slots, slot N = left of pair N, slot N + 4 = right, 16-bit data in the top 16 bits.

Each slot is matched to a test channel by the channel number in its top 3 bits, so channel order does not matter.
Channels 0 and 1 give the index of every captured sample. Reports missing samples (a jump in the index), repeated or
backwards samples, values that do not match the index, and nonzero bits below the top 16.
"""
import argparse
import array
import collections
import sys

SLOTS = 8


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('raw')
    ap.add_argument('--rate', type=int, default=0, help='sample rate, only used to print times')
    ap.add_argument('--show', type=int, default=20, help='how many events to list')
    a = ap.parse_args()

    data = array.array('I')
    with open(a.raw, 'rb') as f:
        data.frombytes(f.read())
    if sys.byteorder != 'little':
        data.byteswap()
    rows = len(data) // SLOTS
    print(f'{a.raw}: {rows} samples' + (f', {rows / a.rate:.3f} s at {a.rate} Hz' if a.rate else ''))

    low_bits = 0
    for v in data:
        low_bits |= v & 0xFFFF
    if low_bits:
        print(f'note: bits below the top 16 are used (mask {low_bits:04x}), ignored')

    # which test channel is in which slot
    slot_of = {}
    for s in range(SLOTS):
        ids = collections.Counter((data[i] >> 29) for i in range(s, len(data), SLOTS * 7) if data[i] >> 16)
        if not ids:
            print(f'slot {s}: silent')
            continue
        ch, cnt = ids.most_common(1)[0]
        share = cnt / sum(ids.values())
        print(f'slot {s}: channel {ch} ({share:.1%} of nonzero samples)')
        if share > 0.9 and ch not in slot_of:
            slot_of[ch] = s
    if 0 not in slot_of or 1 not in slot_of:
        sys.exit('channels 0 and 1 not found: not a capture of counter_<rate>.wav, or too damaged to read')

    def val(row, ch):
        return data[row * SLOTS + slot_of[ch]] >> 16

    def index(row):
        a0, a1 = val(row, 0), val(row, 1)
        if a0 >> 13 != 0 or a1 >> 13 != 1:
            return None
        return ((a1 & 0x1FFF) << 13) | (a0 & 0x1FFF)

    # skip silence at either end
    first = next((r for r in range(rows) if index(r) is not None and val(r, 0) | val(r, 1)), None)
    if first is None:
        sys.exit('no counter found')
    last = next(r for r in range(rows - 1, first - 1, -1) if index(r) is not None and (val(r, 0) or val(r, 1)))

    events = []
    missing = repeated = backwards = bad_rows = unreadable = 0
    mismatch_by_ch = collections.Counter()
    runs = collections.Counter()
    prev = None
    for r in range(first, last + 1):
        n = index(r)
        if n is None:
            unreadable += 1
            events.append((r, 'unreadable channel 0/1'))
            continue
        bad = False
        for ch, s in slot_of.items():
            if ch < 2:
                continue
            exp = (ch << 13) | ((n + ch * 1171) & 0x1FFF)
            if val(r, ch) != exp:
                mismatch_by_ch[ch] += 1
                bad = True
        if bad:
            bad_rows += 1
            if len(events) < 10000:
                events.append((r, f'index {n}: other channels do not match'))
        if prev is not None:
            d = n - prev
            if d > 1:
                missing += d - 1
                runs[d - 1] += 1
                if len(events) < 10000:
                    events.append((r, f'{d - 1} missing before index {n}'))
            elif d == 1:
                pass
            elif d == 0:
                repeated += 1
                events.append((r, f'index {n} repeated'))
            else:
                backwards += 1
                events.append((r, f'index went back from {prev} to {n}'))
        prev = n

    span = last - first + 1
    first_n, last_n = index(first), index(last)
    expected = last_n - first_n + 1
    print(f'counter from index {first_n} to {last_n}: {expected} samples sent, {span} captured')
    print(f'missing {missing}, repeated {repeated}, backwards {backwards}, unreadable {unreadable}, '
          f'rows with other channels wrong {bad_rows} {dict(mismatch_by_ch) if mismatch_by_ch else ""}')
    if missing or repeated or backwards or unreadable or bad_rows:
        if runs:
            print('missing runs (length: count):', dict(sorted(runs.items())))
        for r, e in events[:a.show]:
            t = f' ({r / a.rate:.4f} s)' if a.rate else ''
            print(f'  sample {r}{t}: {e}')
        if len(events) > a.show:
            print(f'  ... {len(events) - a.show} more')
        print('RESULT: NOT bit perfect')
        return 1
    if missing_slots := [c for c in range(SLOTS) if c not in slot_of]:
        print(f'RESULT: bit perfect on {len(slot_of)} channels, channels {missing_slots} not found')
        return 1
    print('RESULT: bit perfect')
    return 0


if __name__ == '__main__':
    sys.exit(main())
