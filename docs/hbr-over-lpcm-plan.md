# Plan: capture HBR audio (Dolby MAT) on Magewell Pro through an HDMI matrix

Status: E1 and E2 implemented and unit tested (`mwcapture/iec61937_parser.h`, `mwcapture/hbr_line_decoder.h`,
`mwcapture-test/hbr_test.cpp`). Every recording in the table under E2 gives the expected result when
run through `tools/hbr_replay`. E4 implemented and unit tested. Nothing has run on hardware yet (E3). Updated 2026-12-18, based on 1.0.0-beta.12.

A Magewell Pro Capture HDMI 4K+ delivers no audio for HDMI HBR, the transport an Apple TV uses for Dolby MAT. If an EZCOO
EZ-MX42HAS-ARC matrix labels the HBR audio as 8 channel, 192 kHz LPCM, the card captures it. When the sample window starts in a usable place, the MAT stream
can be recovered bit for bit.

Scope is **getting intact MAT bursts through the existing IEC 61937 parser**. Decoding MAT is a later step, see
[atmos-decode-plan.md](atmos-decode-plan.md).

## Who does what

| Part | Where | Who |
|---|---|---|
| M: make the matrix label HBR as 24 bit LPCM without manual commands | `ezcoo-fw-tools` repo | owner, needs the hardware |
| E: make ezcapture handle that signal | this repo, branch off `feature/eco-capture` | Windows agent |

**The filter never controls the matrix.** No HTTP, MQTT or serial calls to it, and no retry loop. ezcapture decodes what arrives, or says
clearly that it cannot. It reports that state through the existing web API and webhook (E4). Home Assistant reacts to it and the matrix's
serial bridge sends the commands.

**Known limit:** the matrix starts the sample window at a different place each time audio starts, and only some places can be decoded: 7 of
the 16 starts measured so far. After an unusable start the window has to be moved: by the automation in E4, or by restarting playback.

**Order: E1, then E2, then the hardware check E3, then E4. Nothing in E1 or E2 has to wait for the matrix.** Plain samples from the matrix were tried and not achieved (see part M), so E2 is needed.

## Evidence

Source: Apple TV, 1080p. Firmware 1.34, driver 1.3.4437. Recorded with `mwrawcap` (branch `tools/mwrawcap`), which uses only
the SDK. ezcapture reads the card with the same call and unpacks samples in the same order, checked against its code.

* **Untouched HBR:** `wChannelValid` 0, 48 kHz, every sample zero.
* **Relabelled, 24 bit:** `wChannelValid` 0x0F, `bLPCM` 1, 192000 Hz, 24 bits. No samples lost in any capture.
* **1080p only.** At 4K the card loses samples of any 8 channel audio at 96 or 192 kHz, native LPCM included. That is a separate
  fault, reported to Magewell. Nothing in this plan fixes it.
* **The samples are not the IEC 61937 words.** They are a 24 bit window onto the 32 bit IEC 60958 subframe, in line code.
* **The window start differs each time the audio starts** (measured with 16 and 24 bit labels) and then holds through playback, a seek and a pause. Starts seen:
  5, 6, 8, 9, 12 (usable), 1, 14, 18, 21, 22, 29, 31 (data bits missing, not recoverable). Left and right can also be swapped by one subframe.
* In every recording the burst header starts at pair 0: `Pa` and `Pb` in pair 0, `Pc` in pair 1, `Pd` in pair 1.
* A paused Apple TV keeps sending valid bursts, a loop of 8.
* The payload is Dolby MAT, IEC 61937 type `0x16`, one burst every 61440 bytes (3840 samples, 20 ms). No TrueHD major sync was
  found in 30 s.
* **`Pd` varies between bursts**: 53002, 53004 and 52884 bytes in one title, 53022, 53024 and 52896 in another. It changed on
  about 3 in 4 bursts. In the bursts checked, the last nonzero byte is exactly where `Pd` says.

## Part M: the matrix

### M1: plain samples from the matrix: tried, not achieved

All with HBR arriving and the 16 bit labels applied. Every recording still held line code.

* **`2264` bit 6 always set**, by a firmware patch (`0x0800879E` `00 d0` to `00 bf`): still line code, window start 1. Roll back to the stock page.
* **Receiver** `2201` = `0E`, `08` and `2203` = `B8`, `D8`, `F8`: no visible change.
* **Transmitter** `5002` = `FD`, `FE`: no visible change. `FF`: the samples change, but are still line code.
* **Transmitter audio mode** `5000` = `08`, `10`, `18`: no change seen, with only one of the four audio lines still carrying data.
* Comparing 4608 registers between HBR and 8 channel PCM showed no other HDMI audio setting that the firmware changes.

* **Output 2** (2026-12-18): the same registers on pages `40` and `42`, the same settings, and the same line code once labelled. Either
  output can be used.

### M2: apply the labels automatically

Labels are lost whenever playback restarts. The serial bridge in `ezcoo-fw-tools` gets two buttons per output for Home Assistant, both
disabled by default:

* **Label HBR as PCM** writes the labels, only if that output is sending unlabelled HBR, and checks that they were stored.
* **Move HBR window** writes `60` then `00` to the audio type, which starts the window somewhere else.

E4 has the automation that presses them. By hand, over serial (`WRT B0 <register> <value>`), in this order:

| Output | Labels | Move |
|---|---|---|
| 1 | `5015 04`, `5018 0E`, `5019 0B`, `5261 07`, `5262 03`, `5264 13`, `5260 54`, `5000 00` | `5000 60`, `5000 00` |
| 2 | `4015 04`, `4018 0E`, `4019 0B`, `4261 07`, `4262 03`, `4264 13`, `4260 54`, `4000 00` | `4000 60`, `4000 00` |

Done when, with E4: after a cold start, a playback restart, a title change and an input change, the filter reports `locked` with no
command sent by hand.

## Part E: ezcapture

### E1: parser changes

**E1.1 Varying burst length.** `audio_capture_pin::ShouldChangeMediaType` (in `common/`) asks for a reconnect when `dataBurstSize` changes. With
this stream that would be most bursts, up to 50 a second.

* Add one free function for the buffer size a codec needs: 61440 - 8 = 61432 bytes for `TRUEHD`, the most that fits in the repetition period,
  and the burst size for every other codec, as now.
* Use it in all three places that now use the burst size: `ShouldChangeMediaType`, `DoChangeMediaType` (old and new size) and
  `ProposeBuffers`, which uses `mDataBurstBuffer.size()`.
* A `TRUEHD` burst with `Pd` over 61432 is a corrupt header: drop it and search again.
* `SetActualDataLength` still gets the real `Pd`. The media type itself does not hold the burst size.
* AC3, EAC3 and DTS must behave as before.

**E1.2 Format used by the parser.** `GetDeliveryBuffer` computes `bufferSize` from `mAudioFormat`, which is still the old format on the first frames
after a change. `CopyToBitstreamBuffer` (channel count, depth) and `ParseBitstreamBuffer` (`fs`, for the refresh rate) use it too. Use the
format of the frame being parsed, `newAudioFormat`, in all three.

**E1.2b Finished payload can be overwritten.** When a burst ends and the next header is in the same 1 ms frame, `ParseBitstreamBuffer` carries on and
writes the new burst into `mDataBurstBuffer` before `FillBuffer` has sent the old one. The Apple TV leaves over 8400 bytes between bursts, so it
is not affected, but a standard 61424 byte MAT burst leaves 8. Move a finished payload to a buffer of its own, and have `FillBuffer` send that.

**E1.3 Tests.** The parser is inside the pin, so it cannot be tested now. Move the IEC 61937 parsing state into its own header-only class
in `mwcapture/`, as small as possible. Apart from E1.1, E1.2 and E1.2b, behaviour must not change. `mwcapture-test` cannot link the filter, so the
class must not need the pin, the DirectShow pin classes or a logger: have it return what the pin needs to log and to write for `RECORD_ENCODED`.
Then test:

* 8 channels, 16 bit, 192 kHz, type `0x16`, `Pd` cycling 53002, 53004, 52884: every payload comes out intact.
* The same with `Pd` 61424 and with 61432, starting at every word position in a frame.
* A preamble split across two frames.
* Loss of sync, then recovery. `PAUSE` and `NULL` bursts still skipped.
* The buffer size function: the same for every `TRUEHD` burst, equal to the burst size for AC3, EAC3 and DTS.

Generate the data in the test. Do not commit recordings: they contain film audio.

### E2: line code decoder

A new class, `hbr_line_decoder`, header-only, in `mwcapture/`, with the same limits as the parser class. One 192 sample frame in, 3072 bytes of big
endian IEC 61937 out. They replace the output of `CopyToBitstreamBuffer` for that frame and go to the parser with size 3072.

It has to see **every** eligible frame. The pin now stops probing after 75 ms (`bitstreamDetectionWindowSecs`) and then looks again about once a
second, so do not put the decoder behind `examineBitstream`. While locked, always parse.

**Only try it** on a Pro card with `bLPCM`, 24 bits, 192000 Hz and `wChannelValid` 0x0F.

**Decode.** Each sample is `v = dword >> 8`, 24 line levels, earliest at the top. `adwSamples` order is L0 to L3, then R0 to R3. `S` is the time
slot of the top bit.

```
d = ~(v ^ (v >> 1)) & 0x7FFFFF        // bit b is the data bit of slot S + 23 - b. 1 = level did not change
L = S - 4                             // the bit of d that holds slot 27, the word's MSB
word = 0
for k in 0..15:                       // slot 27 - k holds word bit 15 - k
    if 0 <= L + k <= 22: word |= ((d >> (L + k)) & 1) << (15 - k)
if S == 12: word |= parity(d bits for slots 13..31)    // bits 4..22, gives word bit 0
```

* **Usable when `S` is 4 to 12.** Anything else has lost data bits. Below 4, `L` is negative: guard the shift.
* **Parity:** when `S` is 8 to 11, slots 12 to 31 are all visible and must have even parity. Use it as an error counter. At 12 it has been used up.
  Below 8 it is outside the window.

**Order the words**, for each sample, pairs 0 to 3:

* not swapped: `L[p]`, `R[p]`
* swapped: `R[p]` of the **previous** sample, then `L[p]` of this one. Keep the 4 `R` words of the last sample between frames. They are unknown on
  the first frame after a reset, so use 0.

**Find `S` and the swap.**

1. Try every `S` from 0 to 31 with both orders. For the unusable ones, compare only the visible bits, so that the log can say where the window is.
   For `S` above 23, use the data bits of the next subframe: slots 44 to 59 in place of 12 to 27. Near 23 and 24 only 3 or 4 bits of each
   word are visible, so there the reported slot is only a guess. Usable or not must always be right.
2. Match `Pa` `F872`, `Pb` `4E1F` and the low 7 bits of `Pc` = `0x16`. Do not use other words from the captures (`079E`, `8401`): they are part of
   this source's payload.
3. Lock after 3 matches exactly 3840 samples apart, which takes up to 60 ms. If several positions qualify, take the one that compared the most
   bits. This rule gave one candidate, the right one, in all 12 recordings tried (`S` 5 to 31).
4. While locked, check each expected header. After 3 misses in a row, search again.
5. Reset on a signal change, an input change, a stream restart and a lost frame. `iFrame` counts 0 to 31 and **wraps**, so a lost frame is
   `iFrame != (last + 1) % 32`. Also treat more than 1.5 ms between timestamps as a loss.
6. Reset the parser together with the decoder, or it fills the rest of the current burst with the wrong bytes.

Search cost matters: this runs on the capture thread every 1 ms. Once locked, decode only the one position.

**Never play line code as PCM.** It is loud noise.

* After a signal change, an input change or a stream start on an eligible format, hold back output until there is a lock or 200 ms has passed. This
  replaces the 75 ms limit for eligible formats, they do not add up.
* After a lost frame or a lost lock, keep the last decision while searching: PCM stays audible, line code stays silent.
* No lock and it does not look like line code: normal PCM, as today.
* Locked in an unusable position, or line code with no lock: deliver nothing.
* **Line code test, without knowing `S`:** OR `d` over all 8 channels for at least 10 ms. It is line code if 4 or more of the 23 bits are never 1.
  Slots 0, 1, 4 to 11, 28 and 29 always alternate, and at least 4 of them are visible at every `S`. In 12 recordings the count was 4 to 12. In synthetic
  random, sine, 16 in 24 bit, near-silent and silent PCM it was 0. Check it against real 24 bit, 192 kHz 7.1 PCM too.

**When locked and usable**, set `newAudioFormat.bitDepth` to 16 and `bitDepthInBytes` to 2 **before** `ShouldChangeMediaType`, on every frame:
`LoadFormat` sets them back to 24 bits each time round the loop.

**Show the state.** Log each change of lock, `S`, swap and usable. Report "HBR window unusable (slot N)" in the audio status, so that the user
knows to restart playback.

**Tests.** Write an encoder in the test: words to subframes, to line levels, to a 24 bit window at any `S` and swap. A subframe, as seen in the recordings, in
data bits (1 = level did not change):

| Slots | Content |
|---|---|
| 0 to 3 | `0 0 1 1` in the first subframe of a pair, `0 0 0 0` in the second |
| 4 to 11 | 0 |
| 12 to 27 | the word, LSB first |
| 28, 29, 30 | V = 0, U = 0, C = any |
| 31 | even parity over slots 4 to 31 |

Then:

* All 32 positions and both orders: 4 to 12 give the exact input, the rest are reported unusable, with the right `S` except at 23 and 24.
* Both starting line polarities.
* Lock, lost frame, `iFrame` wrapping from 31 to 0, position change mid stream, and the state carried between frames.
* Random 24 bit PCM, a sine and silence never lock, are held back for no more than 200 ms at the start, and are not muted by a lost frame.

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
| `out2` (output 2) | 29 | yes | unusable, 500 bursts by the visible bits |

### E3: hardware check, after E1 and E2

Needs the owner, with the 24 bit labels applied (see M2). With a usable window the filter should report `TRUEHD`. Confirm one delivered sample every
20 ms and no reconnects in the log after the first. It should recover by itself from a seek and a pause. After a playback restart the labels have to
be applied again first, and the new window may be unusable.

No sound is expected: nothing here decodes MAT.

### E4: report the state, so that Home Assistant can fix it

Add two fields to `status_summary`, and so to `summary` in the state document and the webhook:

| Field | Value | Meaning |
|---|---|---|
| `hbr_state` | `none` | ordinary audio, no signal, audio capture off, or still searching |
| | `no_channels` | there is a video signal but the card reports no audio channels: unlabelled HBR, or no audio at all. It cannot tell which |
| | `unusable` | line code that cannot be decoded: an unusable `S`, or no lock after 200 ms |
| | `locked` | usable window, bursts are being parsed |
| `hbr_attempt` | integer from 0 | goes up by one each time a search ends in `unusable` or `locked` |

* `hbr_attempt` is needed because `web_notifier` skips an update that equals the last one. Without it, a second unusable start in a row would
  not be sent.
* A lost frame that ends in the same decision at the same `S` is not a new attempt: otherwise every glitch sends an update.
* `no_channels` must come from the card's real `wChannelValid` (Debug builds replace 0 with `0x0F`), and must be reported on the path where
  `LoadSignal` finds no audio. `audioInStatus` alone cannot say it: it is also false when nothing was read. Require it for 1 second first, as it is
  normal for a moment when the audio changes.
* Pass both through `audio_input_status`, so that they take the same route as the rest of the status. DeckLink always reports `none` and 0.
* Reset both when the filter loads and when the audio pin stops.
* While `unusable`, keep checking for the 3 matches of E2 at any `S`. Moving the window does not have to change the signal status.

Tests: the JSON of both fields, two `unusable` results in a row send two webhook updates, a repeated identical state sends none, and Debug
builds still report `no_channels`.

The automation is in [homeassistant.md](homeassistant.md#example-hbr-audio-through-an-hdmi-matrix), untested until the bridge has its buttons. At 7
usable starts in 16, ten moves all fail about 1 time in 300.

**As implemented** (`mwcapture/hbr_status_tracker.h`), where it differs from the above:

* The last state is kept while a search runs, and until ordinary audio has lasted 1 second. A `none` in the middle of a label or a move would end
  the automation's loop, and the next `unusable` would start another 10 tries.
* `no_channels` is read before the check for an audio InfoFrame, which returns early.
* The automation only acts at 1080p, and presses Label once per 15 second timer rather than in a loop.

Hardware check, needs the owner: the cases in M2, and the time from the start of playback to `locked`.

## Finishing

* Keep the `.vcxproj` and `CMakeLists.txt` files in step, see `AGENTS.md`. Add new tests to both.
* All five configurations in `.github/workflows/test.yml` must build.
* README: one short section saying what is supported (1080p, this matrix with the labels applied), that some starts need the window moved (E4) or a playback restart, and that 4K is not supported.
* Say which parts were tested on hardware and which only in unit tests.

## Not in this plan

* Decoding MAT to PCM or objects.
* 4K.
* HBR without the matrix. The driver reports no channels for it. Asked in the Magewell ticket.

## Addendum: how to run E3

Added 2026-12-19. It covers E1, E2 and E4 together. Not run yet.

**Mute anything else that could play the matrix's output.** Once labelled, the audio is full scale noise to anything except this filter. Expect
silence from the filter itself.

### Set up

1. Build the `ReleaseTrace` configuration through the solution (the project alone does not have the configuration mapping), or use a with-logging
   build that includes E4. Copy `mwcapture.ax` to a permanent folder on the capture host as `mwcapture-trace.ax`.
2. Close the player, then run `regsvr32 mwcapture-trace.ax` from an admin prompt in that folder.
3. Select **Magewell Pro Capture (Trace)** in the player, with audio capture on.
4. Set the Apple TV to 1080p and play a title that sends Dolby MAT.

### Steps

Note the clock time of each step, to match it to the log. The registers are for output 2, see M2 for output 1.

1. **No labels.** Wait 5 seconds.
2. **Label the audio**, over serial, in this order. Do not use `matrix_relabel.py apply` from the `tools/mwrawcap` branch: it only does output 1 and
   does not write all of these registers.

   ```
   WRT B0 4015 04
   WRT B0 4018 0E
   WRT B0 4019 0B
   WRT B0 4261 07
   WRT B0 4262 03
   WRT B0 4264 13
   WRT B0 4260 54
   WRT B0 4000 00
   ```

3. **Move the window** if the state is `unusable`, waiting 5 seconds between tries, until it locks. If it locks straight away, move it a few times
   anyway, to see what the card reports during a move.

   ```
   WRT B0 4000 60
   WRT B0 4000 00
   ```

4. **Once locked**, play for a minute, then seek, then pause for 10 seconds and resume.
5. **Stop and restart playback.** The labels are lost, so repeat step 2.

### What to look for

The log is `%TEMP%\MagewellTrace_<date>_<time>.log`. This finds the relevant lines:

```powershell
Select-String "$env:TEMP\MagewellTrace_2*.log" -Pattern 'HBR|No valid audio channels|AudioFormat changed|Audio signal change'
```

| Step | Expect |
|---|---|
| 1 | `HBR state: no channels` after about 1 second |
| 2 | `HBR state: unusable` or `locked`, `attempt: 1` |
| 3 | the attempt number goes up with each move, and `none` never appears |
| 4 | one `AudioFormat changed` after the first lock and no more. It recovers from the seek and the pause by itself |
| 5 | `no channels`, then a new attempt after labelling |

While locked, the full log also has about 50 `Found codec` lines a second, one for each burst, and the property page shows `TrueHD`.

* `none` in step 3 means ordinary audio lasted longer than `settle_ms` in `hbr_status_tracker.h`, which then has to be raised.
* `not able to reconnect` means the player refused the TrueHD format. The decoder can still be working, so check for `locked`.

Afterwards, power cycle the matrix to clear the labels, and run the ezcapture installer again to go back to its own trace build.
