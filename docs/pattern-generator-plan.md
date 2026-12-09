# Plan: calibration patterns through the MC/JRVR pipeline

Status: phases 1–3 implemented (see [pattern-generator.md](pattern-generator.md) for the user guide); not yet tested
on the capture host, see [Risks](#risks-to-check-on-the-capture-host). Phase 4 is not started. Everything needed from
DisplayCAL is in [Appendix A](#appendix-a-the-resolve-protocol-as-displaycal-speaks-it), and Appendix B is in
`tools/fake_resolve.py`.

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
| Pixel format | RGB48 (16-bit RGB 4:4:4, the existing `RGB48` `pixel_format` in `common/domain.h`) | Already accepted downstream (the `R210_BGR48` and `BGR10_BGR48` conversions output it), holds 8/10/12-bit code values exactly, and needs no chroma subsampling. |
| Leaving pattern mode | An explicit stop: HTTP `DELETE`, turning off `pattern_resolve_enabled`, or the Resolve connection closing. Plus an optional idle timeout, off by default | DisplayCAL does **not** disconnect at the end of a run (see A.5), so a disconnect alone would leave MC on a black screen after every calibration. |

## Where things are in ezcapture today

| What | Where |
|---|---|
| HTTP routing, controls table, auth | `common/web_api.h`, `common/web_api.cpp` (`controls[]`, `web_api::Handle`, `web_api::Control`) |
| JSON reader/writer (no library) | `common/web_json.h/.cpp` |
| State document | `common/status_snapshot.h/.cpp` |
| CivetWeb server (2 worker threads) | `common/web_server.h/.cpp` |
| Web page source and the generated header | `common/web/index.html` → `common/web_page.h` via `python tools/gen_web_page.py` (CI fails if it is stale: `--check`) |
| How the filter answers the API | `capture_filter::GetWebControl` / `SetWebControl` / `WebControlPending` in `common/capture_filter.cpp`, and the `web_adapter` class in `common/capture_filter.h` |
| Settings persistence | `winreg::RegKey` under `HKEY_CURRENT_USER\mRegKeyBase`, one `SetXxx` setter per setting in `common/capture_filter.cpp` (copy the `SetMetricsPort` pattern) |
| Video pin shared logic | `hdmi_video_capture_pin<F, VF>` in `common/video_capture_pin.h`. `VideoFormatToMediaType`, `ShouldChangeMediaType` and `DoChangeMediaType` are in `common/video_capture_pin.cpp` |
| Magewell pin | `mwcapture/mw_video_capture_pin.cpp`: `GetDeliveryBuffer` (signal polling plus the wait on `mNotifyEvent`, including the existing "no signal" image path) and `FillBuffer` → `video_frame_grabber::grab()` |
| Blackmagic pin | `bmcapture/bm_video_capture_pin.cpp`: `GetDeliveryBuffer` waits on `mFilter->GetVideoFrameHandle()` and takes `mFilter->GetVideoFrame()` (a single latest-frame slot) |
| HDR side data | `hdmi_video_capture_pin::AppendHdrSideDataIfNecessary` (sends `MediaSideDataHDR` and content light level at most once a second) |
| Tests | GoogleTest, `mwcapture-test/*.cpp`. `web_api_test.cpp` shows how `web_api` is driven directly with an `http_request` and a fake `web_target` |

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

Owned by `capture_filter`, shared by the web API, the Resolve client and the video pin. It has no Windows or
DirectShow dependency, so it can be unit tested.

* `pattern`: foreground RGB, background RGB, the bit depth of those values (8, 10 or 12), and the window `x`, `y`,
  `w`, `h` as fractions of the frame. `x`/`y` is the window's top-left corner, as in Resolve (A.3).
* `Start(source)`: switches pattern mode on, showing mid grey at 50% (the same as DisplayCAL's first patch) until a
  pattern arrives. It fails if another source owns the session (see Ownership).
* `Show(pattern, source)`: stores the pattern, bumps `seq`, and calls `Start(source)` first if pattern mode is off.
* `Stop(source)`: switches pattern mode off.
* Ownership: the source that started a session owns it. `Show` from another source is refused with `409` over HTTP,
  or logged and ignored for Resolve. A `DELETE` over HTTP is a manual override and stops a session from any source.
  The Resolve connection closing only stops a session Resolve owns.
* Idle timeout: when `pattern_idle_timeout_s` > 0 and no `Show` has arrived for that long, the session stops. It is
  off (0) by default because DisplayCAL can pause between runs for longer than any sensible timeout (A.5).
* `OnDelivered(seq)`: called by the pin after it delivers a frame. It wakes HTTP callers waiting for that pattern.
* `WaitDelivered(seq, timeout)`: what `?wait=` uses (a `std::condition_variable`).
* Holds a copy of the synthetic signal config (below), refreshed when a control changes.

The pin reads the state once per frame under a short mutex (copying a struct of about 64 bytes). No I/O ever happens
under it.

### 2. Rendering (new, `common/pattern_renderer.h`)

A pure function `render_rgb48(pattern, cx, cy, range, uint16_t* out, size_t strideBytes)`, unit tested in
`mwcapture-test`.

* Code values are converted to 16 bit once per pattern:
  * Full range scales `v * 65535 / (2^bits - 1)` with rounding.
  * Limited range shifts `v << (16 - bits)`, so 10-bit 64/940 become 4096/60160, as video levels expect.
* Window pixel bounds: `x0 = round(x * cx)`, `x1 = round((x + w) * cx)`, clamped to the frame (likewise for y).
  A zero-area window shows only the background.
* Builds a background row and a window row, then `memcpy`s rows. That costs no more than the unavoidable write of
  every sample.
* RGB48 sample order: check how `r210_rgb48.h` writes it and match that byte for byte. It is known to render correctly
  in JRVR.
* **Skip unchanged buffers**: the pin remembers which pattern `seq` each allocator buffer (keyed by its data pointer)
  last held. When a recycled sample already holds the current pattern, nothing is written. In steady state, while
  the calibration software is measuring, almost no memory bandwidth is used even at 4K60. Clear the map when the
  allocator changes, as `UnpinAll` already does in the Magewell pin.

### 3. Pin integration (in `hdmi_video_capture_pin`, so both Magewell and Blackmagic get it)

* `GetDeliveryBuffer` in each pin first checks `PatternActive()`. When it is active, the pin skips the capture wait
  entirely. It waits on a waitable timer (`CreateWaitableTimerEx` with `CREATE_WAITABLE_TIMER_HIGH_RESOLUTION`) set to
  the synthetic frame interval, then calls `video_capture_pin::GetDeliveryBuffer`. Stream state checks
  (`CheckStreamState`, `IsStreamStopped`) still run first, exactly as now.
* Input frames are discarded by not reading them:
  * Magewell Pro: the card keeps writing its ring buffer, and nothing is captured from it. Drain any pipelined capture
    in flight (`DrainPendingCapture`) when pattern mode starts.
  * Magewell USB: the capture callback keeps overwriting `mCapturedFrame`, and nothing reads it.
  * Blackmagic: the filter holds only the latest frame in one slot, and nothing reads it.
* Signal polling continues on Magewell, so the status page still shows the input. The pin must not call
  `OnVideoSignal` with the live format while pattern mode is active.
* Entering pattern mode builds a `video_format` from the synthetic config (`pixelFormat = RGB48`, then
  `CalculateDimensions()`) and calls the existing `OnVideoSignal`. That goes through `ShouldChangeMediaType` →
  `DoChangeMediaType`, which reconnects MC at the pattern resolution, rate and colorimetry. `OnChangeMediaType` →
  `DoSwitchMode` then gives refresh rate and JRVR HDR/SDR profile switching for free. If the reconnect fails, log it,
  stop the session and report the failure in the state document.
* `FillBuffer`: renders (or skips, see above), sets sample times the same way the capture path does for a frame of
  this interval, and attaches HDR side data through the existing `AppendHdrSideDataIfNecessary`. Then it calls
  `pattern_state::OnDelivered(seq)`.
* Leaving pattern mode sets a one-shot force-reconnect flag that makes `ShouldChangeMediaType` return true. The live
  format may happen to equal the synthetic one while the frame writer strategy must still be reset, so this can't
  rely on a format difference. On Magewell, when there is no signal, the existing no-signal path takes over.
* The audio pin is unchanged. It keeps delivering captured audio, or silence when there is no signal.
* Status: `OnVideoFormatLoaded` already reports the output format. Add to the state document a fixed-shape block
  (follow the `null` rules in `docs/web-ui-plan.md`):
  `"pattern": {"active": false, "source": null, "seq": null, "delivered_seq": null, "resolve": "disabled|connecting|connected", "error": null}`.
  Add a "Pattern mode (source)" line on the property page, so it is obvious why the input is being ignored.

### 4. Synthetic signal config (new controls, persisted in the registry like the existing ones)

| Control | Type | Default | Applies |
|---|---|---|---|
| `pattern_width` | integer 640–7680 | 3840 | now (restarts a running session) |
| `pattern_height` | integer 480–4320 | 2160 | now (restarts a running session) |
| `pattern_fps_millihz` | integer 23976–120000 | 60000 | now (restarts a running session) |
| `pattern_signal` | string `sdr709` / `sdr2020` / `hdr10` / `hlg` | `sdr709` | now (restarts a running session) |
| `pattern_range` | string `full` / `limited` | `full` | now (restarts a running session) |
| `pattern_max_luminance` | integer nits 100–10000 | 1000 | now (restarts a running session) |
| `pattern_idle_timeout_s` | integer 0–86400, 0 = never | 0 | now |
| `pattern_resolve_enabled` | boolean | false | now |
| `pattern_resolve_host` | string 1–253 | `127.0.0.1` | now |
| `pattern_resolve_port` | integer 1–65535 | 20002 | now |

* `video_format` mapping, using the field conventions already in `VideoFormatToMediaType`:

  | `pattern_signal` | `colourFormat` | `hdrMeta.transferFunction` |
  |---|---|---|
  | `sdr709` | `REC709` | 4 |
  | `sdr2020` | `BT2020` | 4 |
  | `hdr10` | `BT2020` | 15 (PQ) |
  | `hlg` | `BT2020` | 16 |

  For every signal: `quantisation` is 1 for full or 2 for limited, `fps = millihz / 1000.0`,
  `frameInterval = round(10'000'000 / fps)`, and the aspect ratio is reduced from width:height.
* `hdr10` static metadata:
  * BT.2020 primaries: R 0.708/0.292, G 0.170/0.797, B 0.131/0.046.
  * D65 white 0.3127/0.3290.
  * minDML 0.005, maxDML `pattern_max_luminance`.
  * MaxCLL and MaxFALL equal to `pattern_max_luminance`.

  For the other signals leave `hdrMeta` primaries at zero, so `exists()` is false.
* `pattern_range` must match how the calibration software encodes values. DisplayCAL's "use video levels" sends
  16–235 style values (A.4), so it pairs with `limited`.
* String enums: `to_control_value` only checks a string's length today. Add an optional list of allowed values to
  `control_def` and reject anything else with the existing `400` error shape.

### 5. HTTP API additions (v1, so additive only)

| Method | Path | Does |
|---|---|---|
| GET | `/api/v1/filters/<id>/pattern` | `{"active":true,"source":"http","seq":42,"delivered_seq":42,"pattern":{...},"format":{...}}` |
| PUT/POST | `/api/v1/filters/<id>/pattern[?wait=<ms>]` | shows a pattern and enters pattern mode if needed |
| POST | `/api/v1/filters/<id>/pattern/start` | enters pattern mode showing 50% grey, so the reconnect is done before measuring starts |
| DELETE | `/api/v1/filters/<id>/pattern` | leaves pattern mode. `POST .../pattern/stop` does the same, for Home Assistant's REST command |

PUT body (every key optional except `rgb`):

```json
{"rgb": [940, 940, 940], "background": [64, 64, 64], "bits": 10,
 "x": 0.4, "y": 0.4, "w": 0.2, "h": 0.2}
```

* `rgb` and `background` are integer code values at `bits` (8, 10 or 12), or floats 0–1 when `bits` is omitted.
  Values are checked against the range.
* Defaults: background black, window full frame (`0, 0, 1, 1`).
* `?wait=<ms>` (capped at 5000) holds the response until the first frame carrying this pattern has been handed
  downstream, then returns `200` with `delivered_seq`, or `504` if that took too long.
  * It holds a CivetWeb worker for at most one frame interval plus the reconnect time, so it is safe with the
    existing two workers.
  * This is the advantage over Resolve, where the calibration software can only guess with a fixed settle delay
    (A.6).
* `web_api` currently parses the query string away (`http_request::path` has none). Add a `query` field, filled by
  `web_server`.
* Writes need the token on every address, exactly like a control write (see `web_api::Control`). Reads follow
  `ReadAccess`.
* Add to `web_target`: `PatternGet()`, `PatternShow(pattern, waitMs)`, `PatternStart()` and `PatternStop()`. Drive
  them in `web_api_test.cpp` with the existing fake target style.

### 6. Resolve client (new, `common/resolve_client.h/.cpp`)

* Connection:
  * One thread per filter, started only while `pattern_resolve_enabled` is true. It never runs on a capture thread.
  * It connects out to `pattern_resolve_host:pattern_resolve_port` with Winsock (`getaddrinfo`, IPv4 and IPv6) and
    retries every 1 s, rising to 10 s, while the connection is refused.
  * DisplayCAL only listens while a run is starting, so refusals are normal and are not logged above trace level
    (A.5).
* Stopping:
  * Turning the control off, or the filter being destroyed, closes the socket and joins the thread.
  * Use a blocking `recv` with `SO_RCVTIMEO` of about 1 s, so the thread notices a stop request within a second.
* Framing: a 4-byte big-endian length followed by that many bytes of XML. Lengths of 0 or over 64 KiB close the
  connection. The client never sends anything.
* Parsing:
  * A pure function `parse_resolve(std::string_view xml) -> std::optional<pattern>`, unit tested, with no XML library.
  * A small scanner finds the `color`, `background` and `geometry` elements and reads their double-quoted attributes.
  * It accepts both shapes in A.2. A missing `bits` means 8 and a missing `<background>` means black.
  * Anything it does not understand is logged and ignored, never fatal.
* Lifecycle:
  * The connection completing calls `Start(resolve)`, so the reconnect and refresh rate switch happen while
    DisplayCAL is still setting up, not during the first patch (A.6).
  * Each message calls `Show`.
  * The connection closing (`recv` returns 0 or fails) calls `Stop(resolve)` and goes back to connecting.
  * Ending a calibration therefore leaves MC on DisplayCAL's final black patch until the user stops pattern mode (HTTP
    `DELETE`, the web page button, turning the Resolve control off) or closes DisplayCAL (A.5). The docs must say so.

### 7. UI and docs

* The web page gets a Pattern section: active/source, the Resolve connection state, the current colour swatch, start
  and stop buttons, and the pattern controls. Regenerate `common/web_page.h` afterwards.
* A new `docs/pattern-generator.md` covering:
  * DisplayCAL setup (A.7).
  * Raising DisplayCAL's minimum display update delay to cover MC/JRVR's latency (A.6).
  * How to leave pattern mode after a run.
  * JRVR settings to check (e.g. whether the 3DLUT and tone mapping should be on, depending on whether the display or
    the whole chain is being profiled).
  * curl examples.
* The README gets a feature line.

## Build and test on Windows

* Every new `.cpp` file goes into `common/common.vcxproj`, `common/common.vcxproj.filters` **and**
  `common/CMakeLists.txt`. New tests go into `mwcapture-test/mwcapture-test.vcxproj` **and** the `add_executable` line
  in `mwcapture-test/CMakeLists.txt` (see `AGENTS.md`).
* Winsock: `web_api_test.cpp` already includes `winsock2.h`, and CivetWeb links `ws2_32`. Make `ws2_32.lib` explicit for
  `common` in both build systems anyway.
* MSBuild (what CI's `test.yml` runs), from a Developer PowerShell with vcpkg integrated:
  ```powershell
  msbuild /t:Rebuild /p:Configuration=Debug
  x64\Debug\mwcapture-test.exe
  ```
* CMake:
  ```powershell
  cmake --preset debug; cmake --build --preset debug
  out\build\debug\x64\Debug\mwcapture-test.exe
  ```
* After editing `common/web/index.html`: `python tools/gen_web_page.py`. CI runs it with `--check`.
* End-to-end without DisplayCAL: run the fake server in [Appendix B](#appendix-b-fake-displaycal-resolve-server),
  set `pattern_resolve_enabled` true over the API, and watch MC.

## Phases

1. `pattern_state`, the renderer, pin integration, the HTTP endpoints and the pattern controls. Add tests for the
   renderer, `pattern_state` (ownership, seq, waiting, idle timeout) and the endpoints. Usable from curl.
2. The Resolve client, with parser tests built from the exact strings in A.2 plus malformed input. Test against
   Appendix B first, then DisplayCAL. Usable from DisplayCAL, HCFR, ColourSpace and Calman.
3. The web page section, the property page line and docs.
4. Optional, and the only phase that needs the DisplayCAL source: an `EzcapturePatternGeneratorClient` in DisplayCAL
   that uses the HTTP API with `?wait=`, replacing a fixed settle delay with a delivery acknowledgement. This needs a
   DisplayCAL PR.

## Risks to check on the capture host

* JRVR accepts RGB48 tagged BT.2020/PQ through `DXVA_ExtendedFormat`. The existing R210 path suggests it does, but it
  needs confirming with an HDR10 pattern session.
* MC's behaviour when the reconnect happens while it is in a paused or stopped state.
* Whether JRVR treats synthetic static HDR metadata the same as captured metadata, which affects tone mapping.
* MC/JRVR latency from `FillBuffer` to light on the screen. Measure it with `?wait=` plus a meter so the docs can
  recommend a DisplayCAL update delay.
* Frame pacing from a waitable timer against the display's refresh rate after a rate switch. Pattern content is
  static, so a dropped or repeated frame is harmless. Only the first delivery of a new pattern matters.

## Appendix A: the Resolve protocol as DisplayCAL speaks it

Taken from DisplayCAL (`DisplayCAL/patterngenerators.py`: `GenTCPSockPatternGeneratorServer`,
`ResolveLSPatternGeneratorServer`, `ResolveCMPatternGeneratorServer`; `DisplayCAL/worker.py`: `setup_patterngenerator`,
`patterngenerator_send`, `get_pattern_geometry`, and the end-of-run handling in `exec_cmd`).

### A.1 Roles and transport

* **DisplayCAL is the TCP server**, listening on port `patterngenerator.resolve.port` (default 20002) on all
  interfaces, with a backlog of 1. **The pattern generator (ezcapture) is the client** and connects to it.
* Only DisplayCAL sends. Each message is a 4-byte big-endian unsigned length followed by that many bytes of UTF-8 XML,
  sent with one `sendall`. There is no reply, acknowledgement or heartbeat in either direction. The client must not
  send anything.
* DisplayCAL accepts one client. A second connection waits in the backlog and never receives anything.

### A.2 Message shapes

DisplayCAL sends one of two shapes, chosen by its `patterngenerator.resolve` setting: `CM` (the default) or `LS`.

**CM** (bit depth 10 by default; the values below are 10-bit). This is exactly how one message looks, on one line with
no whitespace between elements:

```xml
<?xml version="1.0" encoding="utf-8"?><calibration><color red="512" green="512" blue="512" bits="10"/><background red="225" green="225" blue="225" bits="10"/><geometry x="0.4500" y="0.4500" cx="0.1000" cy="0.1778"/></calibration>
```

**LS** (always 8-bit, no `bits` attribute, no background, and an XML declaration with a space before `?>`):

```xml
<?xml version="1.0" encoding="UTF-8" ?><calibration><shapes><rectangle><color red="128" green="128" blue="128" /><geometry x="0.4500" y="0.4500" cx="0.1000" cy="0.1778" /></rectangle></shapes></calibration>
```

What the parser must handle:

* Self-closing tags written both with and without a space before `/>`.
* The declaration's `encoding` value in either case.
* Integer attribute values for colours, and values with exactly four decimal places for geometry.

Other Resolve senders (HCFR, Calman, ColourSpace) use the same two shapes, so the parser should also tolerate:

* Attributes in any order.
* Whitespace or newlines between elements.
* Single-quoted attribute values.
* A missing XML declaration.

### A.3 Geometry

* `x`, `y` are the window's **top-left corner**, and `cx`, `cy` its **width and height**, all as fractions (0–1) of
  the frame.
* DisplayCAL works out `cx` and `cy` independently against the display size it assumes, which is the resolution in
  its display setting and 1920×1080 if it doesn't know. The window is therefore not necessarily square in the
  pattern's frame. Render the fractions as given and do not correct the aspect.
* Full-field patches are sent as `x="0.0000" y="0.0000" cx="1.0000" cy="1.0000"` with background equal to foreground.

### A.4 Colour values

DisplayCAL produces RGB as floats `v` in 0–1 and encodes them per channel at `bits` (8 for LS, 10 for CM):

* Full range (default, `patterngenerator.use_video_levels = 0`): `round(v * (2^bits - 1))`, so 0–255 or 0–1023.
* Video levels (`use_video_levels = 1`): the 8-bit 16–235 range, with extra precision from a **bit shift, not
  scaling**: `round(16·2^(bits-8) + v · 219·2^(bits-8))`. So 8-bit is 16–235 and 10-bit is 64–940. This is why
  `pattern_range = limited` maps `v << (16 - bits)`.
* The background is usually **not** black. DisplayCAL keeps a constant average picture level (`patterngenerator.apl`,
  default 0.22) by computing a grey background from the patch size and colour. It is black only when DisplayCAL's
  "darken background" option is on, and equals the foreground for full-field patches.
* With "full field pattern insertion" on, DisplayCAL periodically sends a full-field grey (background = foreground) for
  a few seconds between patches. It is an ordinary message.

### A.5 Connection lifecycle (important for leaving pattern mode)

1. DisplayCAL only creates its listening socket when a measurement, calibration or profiling run starts. Before that,
   connections are refused.
2. It then blocks until a client connects (its log says "waiting for connection" with its host and port). As soon as
   one connects it sends **one 50% grey patch** (`v = 0.5`) and then starts Argyll.
3. During the run it sends one message per patch (A.6).
4. **At the end of a run it does not disconnect.** It sends a full-field black patch (`rgb 0,0,0`, geometry
   `0, 0, 1, 1`) to avoid burn-in and keeps the socket open.
5. The next run (e.g. profiling after calibration, or the user starting another measurement) reuses the open
   connection. It first sends a 50% grey probe; if that send fails, it drops the socket and waits for a new connection.
6. The socket is only closed when the user clicks disconnect in DisplayCAL, a send fails, or DisplayCAL exits.

So a connection can stay open, idle, on a black patch, for an unbounded time between runs. That is why pattern mode
needs an explicit stop and why the idle timeout defaults to off.

### A.6 Timing

* Argyll (`dispcal`/`dispread`) drives the sequence. For each patch it runs a callout that makes DisplayCAL send the
  message, then waits its display update delay plus settle time before reading the instrument. Argyll's own minimum
  update delay (used while DisplayCAL's override is off, the default) is about 200 ms. DisplayCAL's override
  (`measure.override_min_display_update_delay_ms`, `measure.min_display_update_delay_ms`) starts at **20 ms** when
  ticked, which is far too short for MC/JRVR, so the docs must warn about it.
* There is no acknowledgement, so **MC/JRVR's latency from receiving a frame to light on the screen must fit inside
  that delay**. With a few frames of renderer queue at 60 Hz that is usually fine, but the docs should tell users to
  raise the delay if readings look like the previous patch.
* The first patch after connecting (A.5, step 2) arrives just before Argyll starts measuring. If pattern mode only
  started then, MC's reconnect and refresh-rate switch (which can take seconds) would overlap the first readings.
  Start pattern mode as soon as the TCP connection completes, or tell users to `POST .../pattern/start` beforehand.

### A.7 DisplayCAL settings the user needs

| DisplayCAL setting | Config key | Value |
|---|---|---|
| Display | display list | `Resolve` |
| Resolve mode | `patterngenerator.resolve` | `CM` (10-bit, recommended) or `LS` (8-bit) |
| Port | `patterngenerator.resolve.port` | 20002, or match `pattern_resolve_port` |
| Use video levels | `patterngenerator.use_video_levels` | off with `pattern_range = full`, on with `limited` |
| Minimum display update delay | `measure.min_display_update_delay_ms` | raise it if readings lag (A.6) |

If DisplayCAL runs on another PC, `pattern_resolve_host` is that PC's address, and that PC's firewall must allow
inbound TCP on the port.

## Appendix B: fake DisplayCAL Resolve server

For testing the client and the pin without DisplayCAL. It behaves like A.5: it listens, sends 50% grey on connect,
steps through a few patches, sends full-field black and keeps the connection open until Ctrl+C. Pass `--ls` for the
LS shape and `--video` for video levels.

```python
# fake_resolve.py: python fake_resolve.py [--port 20002] [--ls] [--video] [--delay 1.0]
import argparse, socket, struct, time

p = argparse.ArgumentParser()
p.add_argument("--port", type=int, default=20002)
p.add_argument("--ls", action="store_true")
p.add_argument("--video", action="store_true")
p.add_argument("--delay", type=float, default=1.0)
a = p.parse_args()
bits = 8 if a.ls else 10

def enc(v):
    if a.video:
        s = 1 << (bits - 8)
        return round(16 * s + v * 219 * s)
    return round(v * ((1 << bits) - 1))

def msg(rgb, bg=(0, 0, 0), x=0.45, y=0.45, w=0.1, h=0.1778):
    c = [enc(v) for v in rgb]; b = [enc(v) for v in bg]
    if a.ls:
        xml = ('<?xml version="1.0" encoding="UTF-8" ?><calibration><shapes><rectangle>'
               f'<color red="{c[0]:d}" green="{c[1]:d}" blue="{c[2]:d}" />'
               f'<geometry x="{x:.4f}" y="{y:.4f}" cx="{w:.4f}" cy="{h:.4f}" />'
               '</rectangle></shapes></calibration>')
    else:
        xml = ('<?xml version="1.0" encoding="utf-8"?><calibration>'
               f'<color red="{c[0]:d}" green="{c[1]:d}" blue="{c[2]:d}" bits="{bits:d}"/>'
               f'<background red="{b[0]:d}" green="{b[1]:d}" blue="{b[2]:d}" bits="{bits:d}"/>'
               f'<geometry x="{x:.4f}" y="{y:.4f}" cx="{w:.4f}" cy="{h:.4f}"/></calibration>')
    data = xml.encode("utf-8")
    return struct.pack(">I", len(data)) + data

srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(("", a.port)); srv.listen(1)
print(f"waiting for connection on :{a.port}")
conn, addr = srv.accept()
print("connected", addr)
conn.sendall(msg((0.5,) * 3, (0.5,) * 3, 0, 0, 1, 1))   # first patch after connect
time.sleep(3)                                          # DisplayCAL starting Argyll
patches = [(1, 1, 1), (0, 0, 0), (1, 0, 0), (0, 1, 0), (0, 0, 1), (0.5, 0.5, 0.5)]
for rgb in patches:
    conn.sendall(msg(rgb, (0.22,) * 3))
    print("sent", rgb); time.sleep(a.delay)
conn.sendall(msg((0, 0, 0), (0, 0, 0), 0, 0, 1, 1))     # end of run: black, stay connected
print("run finished, connection held open (Ctrl+C to close)")
try:
    while True: time.sleep(1)
except KeyboardInterrupt:
    conn.close(); srv.close()
```
