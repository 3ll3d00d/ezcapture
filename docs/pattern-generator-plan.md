# Plan: calibration patterns through the MC/JRVR pipeline

Status: proposed, nothing implemented.

## Goal

Let calibration software (DisplayCAL first, but also HCFR, Calman, ColourSpace and LightSpace) drive test patterns
through the same path a captured source takes: ezcapture → JRiver MC → JRVR → display. The display is then measured
exactly as it is used, including JRVR's processing, refresh rate switching and HDR profile switching.

When told to, the video pin stops delivering captured frames, discards what the card delivers, and delivers frames it
generates instead. When told to stop, it goes back to the live input.

## Decisions

| Question | Decision | Why |
|---|---|---|
| Protocol | A native HTTP endpoint **and** a Resolve-protocol client, both feeding one pattern state | Resolve needs no DisplayCAL changes and is spoken by every major calibration package. The HTTP endpoint is scriptable, works from Home Assistant/curl, and can tell the caller when a pattern has actually been delivered. |
| madTPG protocol | Not supported | A large binary protocol that also expects 3DLUT, gamma-ramp, OSD and fullscreen calls the filter has no meaning for. |
| Output format | A fixed synthetic format chosen by the filter, not the live signal format | Works with nothing connected to the card, needs one writer instead of one per pixel format, and code values reach JRVR exactly instead of being rounded through YCbCr. |
| Pixel format | RGB48 (16-bit RGB 4:4:4) | Already accepted downstream (the R210/BGR10 conversions output it), holds 8/10/12-bit code values exactly, and needs no chroma subsampling. |

## How it fits together

```
DisplayCAL (Resolve mode, listening :20002) ◄── TCP ── resolve_client thread ─┐
curl / HA / scripts ── PUT /api/v1/filters/<id>/pattern ── web_api ───────────┤
                                                                              ▼
                                                          pattern_state (mutex, seq, cv)
                                                                              │ read per frame
                                         video pin GetDeliveryBuffer/FillBuffer
                                           pattern active? ── yes ─► pace on timer, render RGB48 window
                                                           └─ no ──► existing capture path
```

### 1. `pattern_state` (new, `common/pattern_state.h/.cpp`)

Owned by `capture_filter`, shared by the web API, the Resolve client and the video pin.

* `pattern`: foreground RGB, background RGB, bit depth of those values, window `x`, `y`, `w`, `h` as fractions of the
  frame (the Resolve geometry convention).
* `Show(pattern, source)`: stores the pattern, bumps `seq`, and switches pattern mode on if it is off.
* `Stop(source)`: switches pattern mode off. A source can only stop a session it started, so the Resolve client
  disconnecting cannot end a session started over HTTP.
* `OnDelivered(seq)`: called by the pin after it delivers a frame. It wakes HTTP callers waiting for that pattern.
* `WaitDelivered(seq, timeout)`: what `?wait=` uses.
* Holds a copy of the synthetic signal config (below), refreshed when a control changes.

The pin reads the state once per frame under a short mutex (copying a ~64 byte struct). No I/O ever happens under it.

### 2. Rendering (new, `common/pattern_renderer.h`)

A pure function `render_rgb48(pattern, cx, cy, range, uint16_t* out, stride)` that is unit tested in
`mwcapture-test`.

* Code values are converted to 16 bit once per pattern: full range scales `v * 65535 / (2^bits - 1)` with rounding,
  limited range shifts `v << (16 - bits)`, so 10-bit 64/940 become 4096/60160, as video levels expect.
* Builds a background row and a window row, then `memcpy`s rows. That costs no more than the unavoidable write of
  every sample.
* **Skip unchanged buffers**: the pin remembers which pattern `seq` each allocator buffer (keyed by its data pointer)
  last held. When a recycled sample already holds the current pattern, nothing is written. In steady state, while
  DisplayCAL is measuring, almost no memory bandwidth is used even at 4K60.

### 3. Pin integration (in `hdmi_video_capture_pin`, so both Magewell and Blackmagic get it)

* `GetDeliveryBuffer`: when pattern mode is active, skip the capture wait entirely. Wait on a waitable timer set to
  the synthetic frame interval, then get a delivery buffer. Input frames are discarded by not reading them:
  * Magewell Pro: the card keeps writing its ring buffer, and nothing is captured from it.
  * Magewell USB: the capture callback keeps overwriting `mCapturedFrame`, and nothing reads it.
  * Blackmagic: the filter holds only the latest frame in one slot, and nothing reads it.
* Entering pattern mode builds a `video_format` from the synthetic config and goes through the existing
  `OnVideoSignal` → `ShouldChangeMediaType` → `DoChangeMediaType` path. That reconnects MC at the pattern
  resolution, rate and colorimetry, and `OnChangeMediaType` → `DoSwitchMode` gives refresh rate and JRVR HDR/SDR
  profile switching for free.
* `FillBuffer`: renders (or skips, see above), sets timestamps the way the capture path does, attaches HDR side data
  through the existing `AppendHdrSideDataIfNecessary`, then calls `pattern_state::OnDelivered(seq)`.
* Leaving pattern mode sets a one-shot force-reconnect flag that makes `ShouldChangeMediaType` return true. The live
  format may happen to equal the synthetic one while the frame writer strategy must still be reset, so this can't
  rely on a format difference.
* The audio pin is unchanged. It keeps delivering captured audio, or silence when there is no signal.
* Status: `OnVideoFormatLoaded` already reports the output format. Add a `pattern` block to the state document and a
  "Pattern mode (source)" line on the property page, so it is obvious why the input is being ignored.

### 4. Synthetic signal config (new controls, persisted like the existing ones)

| Control | Type | Default | Applies |
|---|---|---|---|
| `pattern_width` | integer 640–7680 | 3840 | next pattern session |
| `pattern_height` | integer 480–4320 | 2160 | next pattern session |
| `pattern_fps_millihz` | integer 23976–120000 | 60000 | next pattern session |
| `pattern_signal` | string `sdr709` / `sdr2020` / `hdr10` / `hlg` | `sdr709` | next pattern session |
| `pattern_range` | string `full` / `limited` | `full` | next pattern session |
| `pattern_max_luminance` | integer nits 100–10000 | 1000 | next pattern session (HDR10 mastering display and MaxCLL) |
| `pattern_resolve_enabled` | boolean | false | now |
| `pattern_resolve_host` | string | `127.0.0.1` | now |
| `pattern_resolve_port` | integer 1–65535 | 20002 | now |

`hdr10` means BT.2020 primaries, PQ (transfer function 15) and static metadata (D65 white, 0.0050 min,
`pattern_max_luminance` max, MaxCLL equal to max, MaxFALL equal to max). `control_applies` gains a value for "next
pattern session", or reuses `NOW` and documents that a running session is restarted when a format control changes.
Restarting is simpler and is what I'd do.

`pattern_range` must match how the calibration software encodes values. DisplayCAL's "use video levels" sends
16–235 values, so it pairs with `limited`.

### 5. HTTP API additions (v1, so additive only)

| Method | Path | Does |
|---|---|---|
| GET | `/api/v1/filters/<id>/pattern` | `{"active":true,"source":"http","seq":42,"delivered_seq":42,"pattern":{...},"format":{...}}` |
| PUT/POST | `/api/v1/filters/<id>/pattern[?wait=<ms>]` | shows a pattern and enters pattern mode if needed |
| DELETE | `/api/v1/filters/<id>/pattern` | leaves pattern mode (`POST .../pattern/stop` too, for HA's REST command) |

PUT body (every key optional except `rgb`):

```json
{"rgb": [940, 940, 940], "background": [64, 64, 64], "bits": 10,
 "x": 0.4, "y": 0.4, "w": 0.2, "h": 0.2}
```

* `rgb` and `background` are integer code values at `bits` (8, 10 or 12), or floats 0–1 when `bits` is omitted.
  Values are checked against the range.
* `?wait=<ms>` (capped at 5000) holds the response until the first frame carrying this pattern has been handed to the
  renderer, then returns `200` with `delivered_seq`, or `504` if that took too long. It holds a CivetWeb worker for
  at most one frame interval plus the reconnect time, so it is safe with the existing two workers. This is the
  advantage over Resolve, where the calibration software can only guess with a fixed settle delay.
* Needs the same token as a control write. Writes always need the token, even on loopback.

### 6. Resolve client (new, `common/resolve_client.h/.cpp`)

* One thread per filter, started only while `pattern_resolve_enabled` is true. It connects out to
  `pattern_resolve_host:pattern_resolve_port` and reconnects with a backoff (1 s rising to 10 s) while DisplayCAL is
  not listening. It never runs on a capture thread.
* Framing: a 4-byte big-endian length followed by that many bytes of XML. Lengths over 64 KiB close the connection.
* Parsing (pure function, unit tested, no XML library): a small attribute scanner that accepts both shapes DisplayCAL
  sends:
  * Resolve CM (10 bit): `<color red= green= blue= bits=/>`, `<background .../>`, `<geometry x= y= cx= cy=/>`
  * Resolve LS (8 bit): `<shapes><rectangle><color .../><geometry .../></rectangle></shapes>`, where `bits` is
    absent and taken as 8

  Anything it does not understand is logged and ignored, never fatal.
* Receiving the first pattern after connecting enters pattern mode with source `resolve`, and a disconnect leaves it.
  DisplayCAL disconnects when measuring finishes, so the player returns to the live input on its own.

DisplayCAL setup needs no code changes: choose display "Resolve", optionally untick "use video levels" to match
`pattern_range`, start a measurement so DisplayCAL waits for a connection, and ezcapture connects.

### 7. UI and docs

* The web page gets a Pattern section: active/source, the current colour swatch, a stop button and the format
  controls.
* A new `docs/pattern-generator.md` covering DisplayCAL setup, JRVR settings to check (e.g. whether the 3DLUT and tone
  mapping should be on, depending on whether the display or the whole chain is being profiled), and curl examples.
* The README gets a feature line.

## Build

* New `.cpp` files go into `common/common.vcxproj`, `common/common.vcxproj.filters` **and** `common/CMakeLists.txt`.
  New tests go into `mwcapture-test/mwcapture-test.vcxproj` **and** its `CMakeLists.txt` (see `AGENTS.md`).
* Winsock is already linked through CivetWeb. Check `ws2_32` is explicit in both build systems anyway.

## Phases

1. `pattern_state`, the renderer, pin integration, the HTTP endpoints and the format controls, plus tests for the
   renderer and the endpoint. Usable from curl.
2. The Resolve client and its parser tests. Usable from DisplayCAL, HCFR, ColourSpace and Calman.
3. The web page section, the property page line and docs.
4. Optional: an `EzcapturePatternGeneratorClient` in DisplayCAL that uses the HTTP API with `?wait=`, replacing a
   fixed settle delay with a delivery acknowledgement. This needs a DisplayCAL PR.

## Risks to check on the capture host

* JRVR accepts RGB48 tagged BT.2020/PQ through `DXVA_ExtendedFormat`. The existing R210 path suggests it does, but it
  needs confirming with an HDR10 pattern session.
* MC's behaviour when the reconnect happens while it is in a paused or stopped state.
* Whether JRVR treats synthetic static HDR metadata the same as captured metadata, which affects tone mapping.
* Frame pacing from a waitable timer against the display's refresh rate after a rate switch. Pattern content is
  static, so a dropped or repeated frame is harmless. Only the first delivery of a new pattern matters, and the
  `?wait=` acknowledgement covers it.
