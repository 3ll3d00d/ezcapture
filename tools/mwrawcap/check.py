#!/usr/bin/env python3
"""
Checks a capture of counter_<rate>.wav (from testsignal.py) for bit perfect delivery.

  python3 check.py CAPTURE.raw [--rate 96000]

CAPTURE.raw is mwrawcap output, or a RECORD_RAW file from the filter: frames of 192 samples x 8 little endian 32-bit
slots, slot N = left of pair N, slot N + 4 = right, 16-bit data in the top 16 bits.

Each slot is matched to a test channel by the channel number in its top 3 bits, so channel order does not matter.
Channels 0 and 1 give the index of every captured sample. Reports missing samples (a jump in the index), repeated or
backwards samples, values that do not match the index, and nonzero bits below the top 16. Also reports how much of the
capture is in intact stretches, for captures that are only good part of the time, and recognises the line coded samples
the EZCOO matrix sends when its HBR output is relabelled as LPCM.
"""
import argparse
import array
import collections
import sys

SLOTS = 8
WINDOW = 192
# what a silent HBR lane looks like when its biphase mark line code is sent as LPCM samples
LINE_CODED = {0x5455, 0x4455, 0x5555, 0x4555}


def find_slots(data, rows):
    """The channel in each slot, from the 192 sample windows where every slot holds one distinct channel."""
    maps = collections.Counter()
    for r in range(0, rows - WINDOW + 1, WINDOW):
        ids = []
        for s in range(SLOTS):
            seen = {v >> 29 for v in data[r * SLOTS + s:(r + WINDOW) * SLOTS:SLOTS * 8]}
            if len(seen) != 1:
                break
            ids.append(seen.pop())
        if len(set(ids)) == SLOTS:
            maps[tuple(ids)] += 1
    return maps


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

    top = collections.Counter(v >> 16 for v in data[::7])
    coded = sum(c for v, c in top.items() if v in LINE_CODED) / max(sum(top.values()), 1)
    silent = top[0] / max(sum(top.values()), 1)
    print(f'silent {silent:.1%}, line coded {coded:.1%} of values')

    # which test channel is in which slot
    maps = find_slots(data, rows)
    if not maps:
        print('most common values:', ' '.join(f'{v:04x} ({c / sum(top.values()):.1%})' for v, c in top.most_common(6)))
        sys.exit('RESULT: no test signal found')
    chans, cnt = maps.most_common(1)[0]
    slot_of = {ch: s for s, ch in enumerate(chans)}
    print('channel in each slot:', ' '.join(map(str, chans)),
          f'(in {cnt} of {rows // WINDOW} windows' + (f', {len(maps) - 1} other orders seen)' if len(maps) > 1 else ')'))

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
    offset_by_ch = collections.defaultdict(collections.Counter)
    stretch, stretches = 0, []
    runs = collections.Counter()
    prev = None
    for r in range(first, last + 1):
        n = index(r)
        if n is None:
            unreadable += 1
            prev = None
            if stretch:
                stretches.append(stretch)
            stretch = 0
            if len(events) < 10000:
                events.append((r, 'unreadable channel 0/1'))
            continue
        bad = False
        for ch, s in slot_of.items():
            if ch < 2:
                continue
            exp = (ch << 13) | ((n + ch * 1171) & 0x1FFF)
            if val(r, ch) != exp:
                mismatch_by_ch[ch] += 1
                if val(r, ch) >> 13 == ch:
                    offset_by_ch[ch][((val(r, ch) - exp + 4096) & 0x1FFF) - 4096] += 1
                bad = True
        if bad:
            bad_rows += 1
            if len(events) < 10000:
                events.append((r, f'index {n}: other channels do not match'))
        if bad or (prev is not None and n != prev + 1):
            if stretch:
                stretches.append(stretch)
            stretch = 0
        if not bad:
            stretch += 1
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

    if stretch:
        stretches.append(stretch)
    span = last - first + 1
    first_n, last_n = index(first), index(last)
    expected = last_n - first_n + 1
    print(f'counter from index {first_n} to {last_n}: {expected} samples sent, {span} captured')
    print(f'missing {missing}, repeated {repeated}, backwards {backwards}, unreadable {unreadable}, '
          f'rows with other channels wrong {bad_rows} {dict(mismatch_by_ch) if mismatch_by_ch else ""}')
    if missing or repeated or backwards or unreadable or bad_rows:
        if stretches:
            print(f'intact stretches: {len(stretches)}, longest {max(stretches)} samples, '
                  f'{sum(x for x in stretches if x >= WINDOW) / span:.1%} of the signal is in stretches of {WINDOW} or more')
        for ch, o in sorted(offset_by_ch.items()):
            off, c = o.most_common(1)[0]
            if c > mismatch_by_ch[ch] / 2:
                print(f'channel {ch} is mostly {off:+d} samples from where channels 0 and 1 say it should be')
        if runs:
            print('missing runs (length: count):', dict(sorted(runs.items())))
        for r, e in events[:a.show]:
            t = f' ({r / a.rate:.4f} s)' if a.rate else ''
            print(f'  sample {r}{t}: {e}')
        if len(events) > a.show:
            print(f'  ... {len(events) - a.show} more')
        print('RESULT: NOT bit perfect')
        return 1
    print('RESULT: bit perfect')
    return 0


if __name__ == '__main__':
    sys.exit(main())
