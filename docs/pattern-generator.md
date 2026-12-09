# Calibration patterns

The filter can show test patterns instead of the captured picture, so calibration software measures the display
through the same path a captured source takes: ezcapture → JRiver MC → JRVR → display. JRVR's processing, refresh
rate switching and HDR profile switching all apply, exactly as they do when watching.

While pattern mode is on, the video pin ignores the input and delivers frames the filter draws itself. When it ends,
the pin reconnects in the captured format and carries on as before. Audio is not affected.

Patterns can come from:

* **Resolve-protocol software**: DisplayCAL, HCFR, Calman, ColourSpace and LightSpace can all drive a "Resolve" pattern
  generator. The filter connects to the calibration software and shows every pattern it sends.
* **The web API**: `PUT /api/v1/filters/<id>/pattern`, for scripts, curl or Home Assistant. It can also wait until a
  pattern has actually been handed to the renderer.

Both need the web API to change the settings below (see [homeassistant.md](homeassistant.md) for turning it on and
the token). The web page has a Pattern generator card with the settings, the current pattern and start/stop buttons.

## The pattern format

Patterns are always sent as 16-bit RGB 4:4:4 (RGB48, the format JRVR already gets from the Blackmagic R210 path) in a
format chosen by these settings, whatever the input is. Nothing needs to be connected to the card.

| Control | Values | Default |
|---|---|---|
| `pattern_width`, `pattern_height` | 640–7680, 480–4320 | 3840 × 2160 |
| `pattern_fps_millihz` | 23976–120000 (e.g. 59940 for 59.94 Hz) | 60000 |
| `pattern_signal` | `sdr709`, `sdr2020`, `hdr10` (BT.2020 PQ), `hlg` | `sdr709` |
| `pattern_range` | `full`, `limited` | `full` |
| `pattern_max_luminance` | 100–10000 nits, the HDR10 mastering peak, MaxCLL and MaxFALL | 1000 |
| `pattern_idle_timeout_s` | seconds without a new pattern before pattern mode ends, 0 for never | 0 |

Changing any of them while pattern mode is on reconnects in the new format on the next frame.

`hdr10` sends static metadata with BT.2020 primaries, a D65 white point, 0.005 nits minimum and
`pattern_max_luminance` as the peak. JRVR tone maps it as it would captured HDR10, so turn tone mapping off (or set the
peak to the display's) when profiling the display itself.

`pattern_range` says how the code values the calibration software sends are meant: `full` scales them to the whole
16-bit range, `limited` treats them as video levels (10-bit 64–940 become 16-bit 4096–60160).

## DisplayCAL

1. Turn on `pattern_resolve_enabled`. `pattern_resolve_host` and `pattern_resolve_port` are where DisplayCAL runs,
   `127.0.0.1:20002` when it runs on the HTPC itself.
2. In MC, start playing the capture device (the client only connects while the filter is playing).
3. In DisplayCAL set:

   | DisplayCAL setting | Value |
   |---|---|
   | Display | `Resolve` |
   | Resolve mode (`patterngenerator.resolve`) | `CM` (10-bit, recommended) or `LS` (8-bit) |
   | Port | 20002, or whatever `pattern_resolve_port` is |
   | Use video levels | off with `pattern_range = full`, on with `limited` |
   | Minimum display update delay | see below |

4. Start a measurement. DisplayCAL listens and waits for the filter to connect. As soon as it does, pattern mode starts
   (showing 50% grey) and MC switches to the pattern format, before the first patch is measured.

If DisplayCAL runs on another PC, set `pattern_resolve_host` to that PC's address and allow inbound TCP on the port in
its firewall.

The filter retries every 1 s, backing off to 10 s, while nothing is listening, so it can be left enabled.

### Display update delay

The Resolve protocol has no acknowledgement: DisplayCAL sends a patch, waits its display update delay and reads the
meter. MC and JRVR need a few frames to get a new picture onto the screen, so that delay must cover them. Argyll's
default minimum (about 200 ms) is usually enough. If you tick DisplayCAL's "override minimum display update delay" it
starts at 20 ms, which is far too short. Raise it if readings look like the previous patch.

### After a run

DisplayCAL does **not** disconnect when a run ends. It shows full-field black and keeps the connection open for the
next run, so MC stays on a black screen. To get the live picture back, either:

* click Stop on the web page's Pattern generator card, or `DELETE /api/v1/filters/<id>/pattern`,
* turn `pattern_resolve_enabled` off,
* close DisplayCAL (or click its disconnect button), or
* stop playback in MC.

`pattern_idle_timeout_s` can end pattern mode automatically, but DisplayCAL can pause between runs for longer than
any sensible timeout, so it is off by default.

## JRVR settings to check

What should be on depends on what is being measured:

* **Profiling the display on its own** (e.g. to build a 3DLUT for JRVR): turn off JRVR's 3DLUT and tone mapping, and
  any other picture processing, so the patterns reach the display unaltered.
* **Verifying the whole chain**: leave everything as it is used for watching.

JRVR's HDR/SDR profile switching (`hdr_profile_switch`) and refresh rate switching apply to the pattern format the same
way they do to a captured signal.

## The web API

Reads follow the usual rules (no token needed from the same PC), every change needs the token.

| Method | Path | Does |
|---|---|---|
| GET | `/api/v1/filters/<id>/pattern` | pattern mode, the pattern shown and the format |
| PUT/POST | `/api/v1/filters/<id>/pattern[?wait=<ms>]` | shows a pattern, starting pattern mode if needed |
| POST | `/api/v1/filters/<id>/pattern/start` | starts pattern mode on 50% grey, so the reconnect is over before measuring |
| DELETE | `/api/v1/filters/<id>/pattern` | ends pattern mode, whoever started it |
| POST | `/api/v1/filters/<id>/pattern/stop` | the same, for Home Assistant's REST command |

The body of a PUT: `rgb` is required, the rest are optional.

```json
{"rgb": [940, 940, 940], "background": [64, 64, 64], "bits": 10, "x": 0.4, "y": 0.4, "w": 0.2, "h": 0.2}
```

* `rgb` and `background` are code values at `bits` (8, 10 or 12). Leave `bits` out to give them as fractions of the
  full code range, 0 to 1.
* The background defaults to black and the window (top-left `x`, `y`, size `w`, `h`, as fractions of the frame) to the
  whole frame.
* `?wait=<ms>` (at most 5000) holds the response until a frame carrying the pattern has been accepted by the renderer
  and then answers `200` with `delivered_seq`; `504` if that took too long, `409` if pattern mode ended first. That
  is the time the frame entered JRVR's queue, not when it reached the screen.

A session belongs to whatever started it. While DisplayCAL owns one, a PUT is refused with `409`; a DELETE always
works. When the Resolve connection closes it only ends a session Resolve started.

The state document has a `pattern` block, `{"active", "source", "seq", "delivered_seq", "resolve", "error"}`, and the
property page's Video Output box says "Pattern mode (http|resolve)" while it is on.

### curl

```sh
T="Authorization: Bearer <token>"
F=http://htpc:9474/api/v1/filters/default

# switch to pattern mode first so MC's reconnect and the refresh rate switch are out of the way
curl -X POST -H "$T" $F/pattern/start

# a 10% window of 100% white on black, waiting until it has been delivered
curl -X PUT -H "$T" -d '{"rgb": [1023, 1023, 1023], "bits": 10, "x": 0.45, "y": 0.45, "w": 0.1, "h": 0.1}' \
  "$F/pattern?wait=2000"

# full field 50% grey given as fractions
curl -X PUT -H "$T" -d '{"rgb": [0.5, 0.5, 0.5]}' $F/pattern

# HDR10 patterns at 4K 23.976 with a 1000 nit peak
curl -X PUT -H "$T" -d '{"value": "hdr10"}' $F/controls/pattern_signal
curl -X PUT -H "$T" -d '{"value": 23976}' $F/controls/pattern_fps_millihz

# back to the live picture
curl -X DELETE -H "$T" $F/pattern
```

## Testing without DisplayCAL

`tools/fake_resolve.py` behaves like DisplayCAL: it listens, sends 50% grey when the filter connects, steps through a
few patches, then sends black and holds the connection open until Ctrl+C.

```sh
python tools/fake_resolve.py            # 10-bit CM messages on port 20002
python tools/fake_resolve.py --ls       # 8-bit LS messages
python tools/fake_resolve.py --video    # video levels, use with pattern_range = limited
```

Turn on `pattern_resolve_enabled`, play the capture device in MC and run it.

## Notes

* The card keeps capturing while patterns are shown, but nothing reads the frames. The Magewell input status is still
  updated once a second.
* A Blackmagic card with no input signal delivers no frames, so after pattern mode ends MC keeps showing the last
  pattern until a signal arrives.
* A pattern only needs drawing once per sample buffer: buffers the renderer hands back already holding the current
  pattern are not written again, so a patch being measured costs almost no memory bandwidth even at 4K60.
