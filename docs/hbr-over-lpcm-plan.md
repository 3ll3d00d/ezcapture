# HBR audio (Dolby MAT) on Magewell Pro through an HDMI matrix: plan

Updated 2026-12-19, based on 1.0.0-beta.12. This is the only plan: it covers the matrix, its serial bridge, Home Assistant and ezcapture.

A Magewell Pro Capture HDMI 4K+ delivers no audio for HDMI HBR, the transport an Apple TV uses for Dolby MAT. If an EZCOO
EZ-MX42HAS-ARC matrix labels the HBR audio as 8 channel, 24 bit, 192 kHz LPCM, the card captures it. When the sample window starts in a usable
place, ezcapture recovers the MAT stream bit for bit.

Scope is **getting intact MAT bursts through ezcapture's IEC 61937 parser**. The filter then decodes an Apple TV's MAT to 7.1 PCM itself, see
[MAT with PCM](#mat-with-pcm). That is tested with recordings but **not yet with a card and a player**.

## How it fits together

```
Apple TV --HBR--> matrix --"8 ch PCM"--> Magewell card --> ezcapture --7.1 PCM--> player
                    ^                                          |
                    | serial                                   | webhook: hbr_state, hbr_attempt
                  bridge <-------- MQTT buttons -------- Home Assistant
```

1. Playback starts. The matrix sends HBR, the card reports no channels, and ezcapture reports `no_channels`.
2. Home Assistant presses **Label HBR as PCM** on the bridge, which writes the labels to the matrix.
3. ezcapture finds the window and reports `locked` or `unusable`.
4. On `unusable`, Home Assistant presses **Move HBR window** and waits for the next report, up to 10 times.
5. A playback restart clears the labels, and it starts again from 1.

**The filter never controls the matrix.** It only reports what it sees. Home Assistant decides and the bridge writes the registers.

**Known limits**

* 1080p only. At 4K the card loses samples of any 8 channel audio at 96 or 192 kHz.
* 7 of the 16 starts measured so far were usable, so expect two or three tries. Ten moves all fail about 1 time in 300.
* A labelled output is full scale noise to anything but ezcapture. Do not label an output that feeds a TV or AVR.

## Status

| Part | Where | State |
|---|---|---|
| E1 parser, E2 decoder | this repo, `a0f51a7` | done, unit tested, right on all 16 recordings tried |
| E4 state in the web API and webhook | this repo, `78163de` | done, unit tested |
| Home Assistant automation | [homeassistant.md](homeassistant.md#example-hbr-audio-through-an-hdmi-matrix) | written, not run |
| Bridge buttons | `ezcoo-fw-tools`, `ha/bridge` | written, tested on a simulated matrix, not released |
| Label commands by hand, output 2 | | work on the real matrix |
| Everything together | | **not run**, see [Test](#test) |

### Review of E1, E2 and E4, 2026-12-19

The design below is implemented as described. The decoder, parser and tracker tests also pass with GCC on Linux, and the replay tool gives the expected
slot, order and burst count on 15 recordings with 24 bit labels, including `out2`, with 0 parity errors. One with 16 bit labels stays silent. The decoder takes about 0.015 ms per 1 ms frame while searching.

**Fixed before the test:**

1. **Done. Line code could be played as PCM for up to 14 ms.** All-zero samples pass the line code test as PCM. If line code follows with no signal change
   in between, it is delivered until the next 10 ms test ends. Reproduced by putting zeros in front of, and inside, real recordings: 9 to 14 frames
   of full scale noise after a gap of 65 ms or more inside a locked stream, or 400 ms at the start. Whether the matrix or card ever does this is not known.

   Fix, in `hbr_line_decoder::Process`: also compute the OR for the single frame, and return `hold` in place of `pcm` when 4 or more of its bits are
   never 1:

   ```cpp
   result.act = !mLineCodeKnown || mLineCode ? action::silent : frameLineCode ? action::hold : action::pcm;
   ```

   Tests: `ZerosThenLineCodeAtTheStartIsNeverPcm` and `ZerosThenLineCodeMidStreamIsNeverPcm`. Both fail without the fix.
   One frame (1 ms) can still get out when the zeros end part way through it, as its zeros hide the line code from the test.

**Known, no change needed for the test:**

2. Only 24 bit labels are protected. Line code labelled as 16 bit is played as ordinary PCM. The bridge therefore confirms every other label before it
   sets the type to PCM, which is the write that makes the card accept the audio. Do not use `matrix_relabel.py` from `tools/mwrawcap`.
3. If the state goes back to `no_channels` while the automation is moving the window, it waits for the 15 second timer before labelling again.
4. A stretch of zeros longer than about 60 ms while locked changes the output format to PCM at 192 kHz and back, two reconnects.
5. The first CI run of `a0f51a7` failed only because a vcpkg download timed out.

## Set up

Do this once. The card is on **output 2** throughout. For output 1, change the number in the button names.

### 1. Matrix

* Stock firmware, or `norewrite`. Not the `2264` patch.
* Magewell on output 2. Output 1 can feed a TV or AVR as normal.
* Both outputs get the source's one audio format, so the EDID setting of the Apple TV's input must offer Dolby Atmos. If it does, the bridge's Label
  button finds HBR.

### 2. Bridge

The bridge holds the serial port, so nothing here uses serial commands. Until an image with the buttons is released, run the new script in the current image:

1. Copy `ha/bridge/ezcoo_bridge.py` from `ezcoo-fw-tools` to the Docker host.
2. Add `-v /path/to/ezcoo_bridge.py:/app/ezcoo_bridge.py:ro` to the container and recreate it.
3. In Home Assistant, open the **HDMI Matrix** device and enable **Output 2 label HBR as PCM** and **Output 2 move HBR window**. They are disabled by
   default. Check that their entity ids are the ones in the automation.

### 3. ezcapture

1. Take the `installer` artifact of the CI run of the commit that has fix 1 above, or a later one.
2. Install it with **Install the trace builds** ticked.
3. Select **Magewell Pro Capture (Trace)** in the player. On its property page turn on audio capture, tick **Enable?** in the Web API
   row (the webhook needs it), and set the webhook to `http://<home assistant>:8123/api/webhook/ezcapture-lounge`. Apply, then restart playback.
4. The status line must show `webhook: Last sent, answered 200`.

### 4. Home Assistant

1. Add the sensor and the automation from [homeassistant.md](homeassistant.md#example-hbr-audio-through-an-hdmi-matrix). If a sensor already uses that
   webhook, add **Capture HBR state** to its trigger block.
2. Leave the automation **off** for now.

### 5. Apple TV

1080p, 50 or 60 Hz, **Match Frame Rate off**, audio format automatic with Dolby Atmos on.

## Test

Nothing is timed and no clock times have to be written down: Home Assistant's **Activity** page for `Capture HBR state` and the two buttons records the
order, and so does the ezcapture log. Mute the capture PC first.

### A. By hand, automation off

Everything is done from the Home Assistant page and the Apple TV remote.

| # | Do | Expect in `Capture HBR state` |
|---|---|---|
| A1 | Play the Atmos title | `no_channels` |
| A2 | Press **Label** | `unusable` or `locked`, attempt 1 |
| A3 | Press **Move** until `locked`, waiting for the attempt number to change each time | attempt goes up by one per press, and never `none` |
| A4 | Seek, then pause for about 10 seconds and resume | still `locked`, or back to it by itself |
| A5 | Stop and play again | `no_channels` |

If A2 stays at `no_channels`, the bridge log says why: not HBR, no reply, or labels that did not stick.

**Stop here if A3 never locks in 15 presses**, or the attempt number does not change. Send the logs.

### B. Automation on

Turn the automation on. Touch nothing but the Apple TV remote. Each case must end in `locked` by itself:

| # | Case |
|---|---|
| B1 | Start an Atmos title |
| B2 | Stop it and start another |
| B3 | Switch output 2 to another input and back |
| B4 | Leave the player stopped, start the title, then start the player |
| B5 | Power cycle the matrix while the title plays |
| B6 | Play something that is not HBR, e.g. stereo PCM. Expect normal sound, `none`, and nothing written by the bridge |
| B7 | Match Frame Rate on, with a 24p title at 1080p. All recordings so far are from one 1080p setup, so this rate is not proven |
| B8 | A whole film. Expect no change of state after the first `locked` |

### C. Read the log

Once, after A and B:

```powershell
Select-String "$env:TEMP\MagewellTrace_2*.log" -Pattern 'HBR|No valid audio channels|AudioFormat changed|No audio delivered|not able to reconnect|Dropped TrueHD'
```

| Look for | Meaning |
|---|---|
| `Decoding Dolby MAT, 12 bed channels and 16 objects` after the first lock | right for an Apple TV |
| `Unable to decode ... Dolby MAT burst`, `No audio delivered: Dolby MAT not decoded` | the layout was not recognised. Keep a recording |
| `AudioFormat changed` while locked | one after the first lock is right, any more are a fault |
| `HBR lost frame`, `burst header missing`, `parity errors` while locked | samples lost or damaged. There should be none in B8 |
| `not able to reconnect` | the player refused the format. The decoder can still be working: check for `locked` |
| About 50 `Found codec` lines a second while locked (full log) | one per burst, as it should be |

Copy the log, the bridge log and the Home Assistant activity of any failed case to the share.

### Done when

* B1 to B5 reach `locked` with no command sent by hand, and B6 is unaffected.
* B8 has no lost frame, parity error or second format change.
* B7 is either the same as B1 or written down as a limit.

Then release the bridge image and mark the README section as tested.

### To undo

Turn the automation off and power cycle the matrix, which clears the labels. Select the normal filter in the player again.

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

## MAT with PCM

What an Apple TV sends for Atmos, worked out from five recordings of two or more titles. `mwcapture/mat_pcm_decoder.h` decodes it.

* A burst is 20 ms in two halves of 480 samples at 48 kHz. It starts `07 9E` and usually `00 09`, but not the
  20 byte code that comes before TrueHD. A burst with no metadata in its first half seems to start differently. The second half follows `C3 C5 C1`, the end is `C3 C5 C2`.
* Each half is metadata and then one block for each channel: `83 41`, `4` and a 12 bit size, 2 bytes that the size includes, the samples and 1 more byte.
  The samples are 16 bit big endian PCM. The LFE, channel 3, has 120 samples instead of 480.
* The metadata has `06`, `4` and a 12 bit size, then an Evolution frame, the container TrueHD uses too. Payload 11 in it is standard Object Audio
  Metadata, read as the [oamd](https://github.com/harletty/oamd) and [truehdd](https://github.com/harletty/truehdd) crates do (Apache 2.0).
* All of the recordings have 28 channels: a 7.1.4 bed (L R C LFE Lss Rss Lrs Rrs Lfh Rfh Lrh Rrh) and 16 objects. The bed has been silent apart from the LFE.
* Metadata comes every 512 samples, so some halves have none. `11 04 xx aa yy bb 04 01 42` says where it applies:
  32 * (14 - (`yy` >> 3)) samples into the half. `aa`, the low 3 bits of `yy` and the high 2 of `bb` are fixed within a stream but differ between them:
  `DC`, 1, `40` in three recordings, `FC`, 0, `40` in one and `0C`, 7, `C0` in one. Updates are then exactly 512 samples apart in all five.
* harletty-bridge cannot read this, it needs a TrueHD start code in the MAT.

Objects are placed with constant power between the front, side and back pairs, with the centre between the fronts, and between ear level and the height
speakers if the layout has them, and moved over the ramp time in the
metadata. Object size, zones, snap, distance, screen scaling and priority are ignored: none of the recordings use them. The log says
`Atmos metadata that is not used` if a title does, or if it has other kinds of element (`elements`), an offset for the whole payload (`offset`), a place
below ear level (`below`) or no update time that is understood (`time`). When the sum is too loud for 24 bits a limiter that looks 5 ms ahead turns all of the channels down
together, the log has a line for each 10 seconds that needed it, `Atmos turned down by`.

## Design reference: matrix and bridge

### Registers

| Output | Labels | Move |
|---|---|---|
| 1 | `5015 04`, `5018 0E`, `5019 0B`, `5261 07`, `5262 03`, `5264 13`, `5260 54`, then `5000 00` | `5000 60`, `5000 00` |
| 2 | `4015 04`, `4018 0E`, `4019 0B`, `4261 07`, `4262 03`, `4264 13`, `4260 54`, then `4000 00` | `4000 60`, `4000 00` |

By hand, with the bridge stopped, each is `WRT B0 <register> <value>`. The audio type (`x000`) goes last.

### Buttons

* **Label** writes only if that output is sending unlabelled HBR: audio type `60`, or channel status sample rate `09`. It reads the labels back, rewrites any
  that did not stick, and only then sets the audio type.
* **Move** does nothing while the audio is unlabelled. It cannot tell labelled HBR from real 8 channel, 192 kHz PCM, so press it only on `unusable`.
* Both take 1 to 2 seconds.

### Plain samples from the matrix: tried, not achieved

All with HBR arriving and the 16 bit labels applied. Every recording still held line code.

* **`2264` bit 6 always set**, by a firmware patch (`0x0800879E` `00 d0` to `00 bf`): still line code, window start 1. Roll back to the stock page.
* **Receiver** `2201` = `0E`, `08` and `2203` = `B8`, `D8`, `F8`: no visible change.
* **Transmitter** `5002` = `FD`, `FE`: no visible change. `FF`: the samples change, but are still line code.
* **Transmitter audio mode** `5000` = `08`, `10`, `18`: no change seen, with only one of the four audio lines still carrying data.
* Comparing 4608 registers between HBR and 8 channel PCM showed no other HDMI audio setting that the firmware changes.
* **Output 2** (2026-12-18): the same registers on pages `40` and `42`, the same settings, and the same line code once labelled. Either
  output can be used.

## Design reference: ezcapture

As implemented, in `mwcapture/iec61937_parser.h`, `hbr_line_decoder.h` and `hbr_status_tracker.h`, tested in `mwcapture-test/hbr_test.cpp`.
`tools/hbr_replay` runs a recording through the decoder and parser.

### E1: parser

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

**Show the state.** Log each change of lock, `S`, swap and usable. Report "HBR slot N unusable" in the audio status, so that the user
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

**Real data.** The owner has recordings, checked with `tools/hbr_replay`:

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

**As implemented** (`mwcapture/hbr_status_tracker.h`), where it differs from the above:

* The last state is kept while a search runs, and until ordinary audio has lasted 1 second. A `none` in the middle of a label or a move would end
  the automation's loop, and the next `unusable` would start another 10 tries.
* `no_channels` is read before the check for an audio InfoFrame, which returns early.
* The automation only acts at 1080p, and presses Label once per 15 second timer rather than in a loop.

## Not in this plan

* 4K.
* HBR without the matrix. The driver reports no channels for it. Asked in the Magewell ticket.
