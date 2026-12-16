# Plan: capture HBR audio (Dolby MAT) on Magewell Pro through an HDMI matrix

Status: proven offline from recordings, nothing implemented. 2026-12-16, based on 1.0.0-beta.12.

A Magewell Pro Capture HDMI 4K+ delivers no audio for HDMI HBR, the transport an Apple TV uses for Dolby MAT. If an EZCOO
EZ-MX42HAS-ARC matrix labels the HBR audio as 8 channel, 192 kHz LPCM, the card captures it and the MAT stream can be recovered
bit for bit.

Scope is **getting intact MAT bursts through the existing IEC 61937 parser**. Decoding MAT is a later step, see
[atmos-decode-plan.md](atmos-decode-plan.md).

## Who does what

| Part | Where | Who |
|---|---|---|
| M: make the matrix send a stable, correctly labelled signal | `ezcoo-fw-tools` repo | owner, needs the hardware |
| E: make ezcapture handle that signal | this repo, branch off `feature/eco-capture` | Windows agent |

**The filter never controls the matrix.** No HTTP, MQTT or serial calls, and no retry loop. The matrix has to be right by
itself. ezcapture decodes what arrives, or says clearly that it cannot.

**Order: E1 can start now. M1 decides whether E2 is needed, so do not start E2 before its result is known.**

## Evidence

Source: Apple TV, 1080p. Firmware 1.34, driver 1.3.4437. Recorded with `mwrawcap` (branch `tools/mwrawcap`), which uses only
the SDK. ezcapture reads the card with the same call and unpacks samples in the same order, checked against its code.

* **Untouched HBR:** `wChannelValid` 0, 48 kHz, every sample zero.
* **Relabelled, 24 bit:** `wChannelValid` 0x0F, `bLPCM` 1, 192000 Hz, 24 bits. No samples lost in any capture.
* **1080p only.** At 4K the card loses samples of any 8 channel audio at 96 or 192 kHz, native LPCM included. That is a separate
  fault, reported to Magewell. Nothing in this plan fixes it.
* **The samples are not the IEC 61937 words.** They are a 24 bit window onto the 32 bit IEC 60958 subframe, in line code.
* **The window start differs each time the audio starts** and then holds through playback, a seek and a pause. Starts seen:
  5, 6, 8, 9, 12 (usable), 14, 18, 21, 22, 31 (data bits missing, not recoverable). Left and right can also be swapped by one subframe.
* A paused Apple TV keeps sending valid bursts, a loop of 8.
* The payload is Dolby MAT, IEC 61937 type `0x16`, one burst every 61440 bytes (3840 samples, 20 ms). No TrueHD major sync was
  found in 30 s.
* **`Pd` varies between bursts**: 53002, 53004 and 52884 bytes in one title, 53022, 53024 and 52896 in another. It changed on
  about 3 in 4 bursts. In the bursts checked, the last nonzero byte is exactly where `Pd` says.

## Part M: the matrix

### M1: get plain samples out (do this first)

Suspect: receiver register `2264` bit 6, believed to choose between line code and plain samples. The V1.04 routine at `0x080086FC`
sets it to 0 for HBR and 1 for other audio. Writing it over serial had no visible effect, but it read 0 again by the first read, 86 ms
later, so that test is not conclusive.

1. Build a test image from `EZ-MX42HAS-ARC-V1.04-norewrite.bin`: at `0x0800879E` change `00 d0` (`beq`) to `00 bf` (`nop`), so the bit
   is always 1. Only flash page `0x08008000` (2 KB) changes.
2. Check that the unit's flash matches the expected image, prepare the unpatched page for rollback, then flash the one page. The method is in
   `firmware/arc/README.md` of `ezcoo-fw-tools`. **The owner decides when to flash.**
3. Apple TV at 1080p, audible Atmos. Write the 16 bit labels below, then capture with `mwrawcap` and again with ezcapture.
4. Restart playback and repeat, at least 5 times.

Labels, over serial (`WRT B0 <register> <value>`): `5015 04`, `5018 0E`, `5261 07`, `5260 57`, `5264 13`, `5000 00`.

| Result | Next |
|---|---|
| `F872 4E1F` in the top 16 bits, every time | Best case. E2 is not needed. Go to M2 |
| Line code, window still moves | The bit is not the answer. Roll back, go to M1b |
| Line code, window fixed at 4 to 12 | Do E2, then M2 |
| No audio | Roll back, go to M1b |

Risk: HBR to a real AVR on either output may stop working with this patch. Check it before keeping the patch.

**M1b.** Look in the firmware for what starts the audio output, and for a register that sets sample width or alignment. Toggling `5000`
(`60`, then `00`) moves the window, so start with what that register restarts. If nothing fixes the position, stop and review. Do
not add a retry loop to ezcapture.

### M2: write the labels in firmware

Serial writes are lost whenever playback restarts, so they are for testing only. Patch the firmware to write the labels itself whenever
HBR arrives, for output 1. Find the routine that writes `5000` and the audio InfoFrame on an audio change. Use the 16 bit
labels if M1 gives plain samples. If E2 is needed, add `5019 0B`, `5262 03` and `5260 54` for 24 bit.

Done when: after a cold start, a playback restart, a title change and an input change, ezcapture gets audio with no serial command
sent and the bridge container stopped.

## Part E: ezcapture

### E1: needed whatever M1 shows

**E1.1 Varying burst length.** `audio_capture_pin::ShouldChangeMediaType` asks for a reconnect when `dataBurstSize` changes. With this
stream that would be most bursts, up to 50 a second.

* Size the buffer once for `TRUEHD`: 61440 - 8 = 61432 bytes, the most that fits in the repetition period.
* Do not reconnect for a burst that fits the negotiated buffer. Reconnect only if one is larger.
* `SetActualDataLength` still gets the real `Pd`.
* `DoChangeMediaType` uses `dataBurstSize` for both old and new sizes. Keep the two functions consistent.
* Check that AC3, EAC3 and DTS behave as before.

**E1.2 Buffer size passed to the parser.** `GetDeliveryBuffer` computes `bufferSize` from `mAudioFormat`, which is still the old format on
the first frames after a change. `CopyToBitstreamBuffer` also uses it. Use the format of the frame being parsed, in both.

**E1.3 Tests.** The parser is inside the pin, so it cannot be tested now. Move the IEC 61937 parsing state into its own header-only class
in `mwcapture/`, as small as possible and with no change in behaviour. Then test in `mwcapture-test`:

* 8 channels, 16 bit, 192 kHz, type `0x16`, `Pd` cycling 53002, 53004, 52884: every payload comes out intact.
* A burst starting at any word in a frame, and a preamble split across two frames.
* Loss of sync, then recovery. `PAUSE` and `NULL` bursts still skipped.
* Varying `Pd` does not ask for a media type change.

Generate the data in the test. Do not commit recordings: they contain film audio.

**E1.4 Hardware check.** Once M1 gives plain samples: no decoder is needed, and the existing probe should report `TRUEHD`. Confirm one
delivered sample every 20 ms, no reconnects in the log, and recovery after a seek, a pause and a playback restart.

### E2: line code decoder (only if M1 says so)

A new class, `hbr_line_decoder`, header-only, in `mwcapture/`. One 192 sample frame in, 3072 bytes of big endian IEC 61937 out, into
`mCompressedBuffer`, followed by `ParseBitstreamBuffer(3072)` as usual.

**Only try it** on a Pro card with `bLPCM`, 24 bits, 192000 Hz and `wChannelValid` 0x0F.

**Decode.** Each sample is `v = dword >> 8`, 24 line levels, earliest at the top. `adwSamples` order is L0 to L3, then R0 to R3. `S` is the time
slot of the top bit.

```
d = ~(v ^ (v >> 1)) & 0x7FFFFF        // bit b is the data bit of slot S + 23 - b. 1 = level did not change
L = S - 4                             // the bit of d that holds slot 27, the word's MSB
word = 0
for k in 0..15:                       // slot 27 - k holds word bit 15 - k
    if L + k <= 22: word |= ((d >> (L + k)) & 1) << (15 - k)
if S == 12: word |= parity(d bits for slots 13..31)    // bits 4..22, gives word bit 0
```

* **Usable when `S` is 4 to 12.** Anything else has lost data bits.
* **Parity:** when `S` is 8 to 11, slots 12 to 31 are all visible and must have even parity. Use it as an error counter. At 12 it has been used up.
  Below 8 it is outside the window.

**Order the words**, for each sample, pairs 0 to 3:

* not swapped: `L[p]`, `R[p]`
* swapped: `R[p]` of the **previous** sample, then `L[p]` of this one. Keep 4 words between frames.

**Find `S` and the swap.**

1. Try every `S` from 0 to 31 with both orders. For the unusable ones, compare only the visible bits, so that the log can say where the window is.
   For `S` above 22, use the data bits of the next subframe: slots 44 to 59 in place of 12 to 27.
2. Match `Pa` `F872`, `Pb` `4E1F` and the low 7 bits of `Pc` = `0x16`. Do not use other words from the captures (`079E`, `8401`): they are part of
   this source's payload.
3. Lock after 3 matches exactly 3840 samples apart. With few visible bits chance matches are common, so spacing is what decides.
4. While locked, check each expected header. After 3 misses in a row, search again.
5. Reset on a signal change, an input change, a stream restart and any gap in `iFrame` or the timestamps.

Search cost matters: this runs on the capture thread every 1 ms. Once locked, decode only the one position.

**Never play line code as PCM.** It is loud noise.

* On an eligible format, hold back output until there is a lock or 200 ms has passed.
* No lock and it does not look like line code: normal PCM, as today.
* Locked in an unusable position, or line code with no lock: deliver nothing.
* Line code test: slots 4 to 11 carry no data and alternate every bit, and V and U (slots 28, 29) are also 0 in every capture. A constant
  `5555..` or `AAAA..` in every sample also counts as line code. Test this rule against real 24 bit, 192 kHz 7.1 PCM.

**When locked and usable**, set `newAudioFormat.bitDepth` to 16 and `bitDepthInBytes` to 2 **before** `ShouldChangeMediaType`.

**Show the state.** Log each change of lock, `S`, swap and usable. Report "HBR window unusable (slot N)" in the audio status, so that the user
knows the matrix is at fault.

**Tests.** Write an encoder in the test: words to subframes (preamble, slots 4 to 11 zero, data in slots 12 to 27 LSB first, V, U, C, parity), to line
levels, to a 24 bit window at any `S` and swap. Then:

* All 32 positions and both orders: 4 to 12 give the exact input, the rest are reported unusable with the right `S`.
* Both starting line polarities.
* Lock, lost frame, position change mid stream, and the state carried between frames.
* Random 24 bit PCM, and a sine, never lock and are never muted for more than 200 ms.

**Real data.** The owner has recordings for a manual check:

| Recording | `S` | Swapped | Expect |
|---|---|---|---|
| `atv_1080_24bit_1` | 9 | yes | 1500 bursts, 0 parity errors |
| `atv_1080_24bit_2` | 12 | yes | 500 bursts |
| `atv_1080_24bit_4` | 8 | no | 500 bursts, 0 parity errors, paused |
| `tog_3` | 6 | no | full data |
| `tog_4`, `hold_1` to `hold_3` | 5 | yes | full data |
| `atv_1080_24bit` | 14 | no | unusable |
| `atv_1080_24bit_5` | 31 | no | unusable |

## Finishing

* Keep the `.vcxproj` and `CMakeLists.txt` files in step, see `AGENTS.md`. Add new tests to both.
* All five configurations in `.github/workflows/test.yml` must build.
* README: one short section saying what is supported (1080p, this matrix, patched firmware) and that 4K is not.
* Say which parts were tested on hardware and which only in unit tests.

## Not in this plan

* Decoding MAT to PCM or objects.
* 4K.
* HBR without the matrix. The driver reports no channels for it. Asked in the Magewell ticket.
