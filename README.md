# voip-utility

A command-line SIP/VoIP testing utility built on PJSIP/PJSUA for automated
telephony testing, audio analysis, and call verification. It can register with a
PBX, place and answer calls, send and verify DTMF, play and record audio, detect
tones/beeps with FFT analysis, negotiate codecs, and drive scripted call flows
with explicit pass/fail criteria — either as one-shot commands, JSON test
scenarios, or a long-running daemon controlled over D-Bus.

## Contents

- [Features](#features)
- [Building](#building)
- [Configuration](#configuration)
- [Command reference](#command-reference)
- [Automated testing](#automated-testing)
  - [Legacy test format](#legacy-test-format)
  - [Step-based call-flow format](#step-based-call-flow-format)
- [D-Bus daemon](#d-bus-daemon)
- [Interactive REPL](#interactive-repl)
- [Peer-to-peer / codec testing](#peer-to-peer--codec-testing)
- [Testing recipes](#testing-recipes)
- [Running the test suites](#running-the-test-suites)
- [Exit codes](#exit-codes)
- [Troubleshooting](#troubleshooting)

## Features

- **SIP registration** — register accounts with a PBX/registrar over UDP, TCP, or TLS.
- **Outbound & inbound calls** — place calls, auto-answer, hang up with SIP codes.
- **DTMF**: send digits as RFC 4733 events, in-band tones or SIP INFO, and verify
  received digits with the method and duration each arrived by (both directions).
- **Audio playback & recording** — play WAV files into a call, record call audio.
- **Audio analysis** — FFT-based frequency and level detection; beep counting. The
  sample rate is detected from the file, so timing is correct at any rate.
- **Live analysis** — real-time beep/level detection *during* a call via a media tap.
- **Automated tests** — two JSON formats: a simple legacy format, and an
  event-driven **step** format where each step has explicit pass/fail criteria
  and timing windows (connect timing, beep frequency/cadence, sustained audio,
  DTMF, bounded hangup).
- **Codec control** — restrict/prefer codecs with `--codecs`, and make direct
  **peer-to-peer** calls (no PBX) to verify exactly which codec is negotiated.
- **D-Bus daemon** — run as a service and control calls / receive live events
  (call state, incoming, DTMF, beeps, media level, hangup) over D-Bus.
- **Interactive REPL** — a readline-style client of the daemon for driving calls
  by hand.
- **Unit tests** — a host-side unit-test suite (Unity) that needs no PBX.

## Building

```bash
# Build tools + libraries (Ubuntu 22.04+/Debian 12+ example)
sudo apt install build-essential meson ninja-build pkg-config \
                 libssl-dev libfftw3-dev libcjson-dev libasound2-dev \
                 uuid-dev libsrtp2-dev libopus-dev libsystemd-dev

# PJSIP must be built from source — see BUILD.md

meson setup build
ninja -C build
# binary at build/voip-utility
```

Requirements: PJSIP/PJSUA 2.x (from source), **OpenSSL 3.0+** (must match the
PJSIP build), ALSA, FFTW3 (single precision), cJSON, libsrtp2, uuid, and
libsystemd (for the D-Bus daemon). Opus is optional. See **[BUILD.md](BUILD.md)**
for full instructions and troubleshooting.

## Configuration

A JSON config file defines SIP accounts and analysis/TLS settings. Point at it
with `-c <file>`; without `-c`, `./voip-utility.json`,
`~/.config/voip-utility/config.json`, and `/etc/voip-utility/config.json` are
searched.

The same JSON document can also be supplied **inline**, without writing a file:
`--config-json '<json>'` passes it as an argument, and `-c -` reads it from
stdin. Both accept the exact schema below and take precedence over the file
search (`--config-json` wins over `-c`). This is convenient for scripting and
test harnesses that build accounts programmatically and want to keep credentials
out of on-disk config files.

```bash
voip-utility --config-json '{"accounts":[{"id":"a","username":"1001","server":"pbx"}]}' register -a a
echo '{"accounts":[...]}' | voip-utility -c - register -a a
```

```json
{
  "accounts": [
    {
      "id": "alice",
      "username": "1001",
      "password": "secret",
      "server": "pbx.example.com",
      "port": 5060,
      "transport": "udp",
      "srtp": "disabled",
      "enabled": true
    }
  ],
  "beep_detection": {
    "min_level_db": -40,
    "min_duration_sec": 0.05,
    "max_duration_sec": 5.0,
    "target_freq_hz": 0,
    "freq_tolerance_hz": 50
  },
  "tls": {
    "ca_file": "/path/to/ca.crt",
    "cert_file": "/path/to/client.crt",
    "key_file": "/path/to/client.key",
    "verify_server": false
  }
}
```

**Account fields:** `id` (required), `username` (required), `server` (required),
`password`, `port` (default 5060), `transport` (`udp`/`tcp`/`tls`), `srtp`
(`disabled`/`optional`/`mandatory`), `realm`, `display_name`, `proxy` (outbound
proxy URI), `auth_id` (authorization ID when it differs from `username`),
`use_sips` (TLS: `sips:` scheme vs `sip:...;transport=tls`), `reg_timeout_sec`,
`enabled`, and `register` (set to `false` for a **local / peer-to-peer** account
added without a registrar — see [Peer-to-peer testing](#peer-to-peer--codec-testing)).

**`beep_detection`** tunes tone detection: `min_level_db` (sensitivity),
`min`/`max_duration_sec` (accepted beep length), `target_freq_hz` (0 = any),
`freq_tolerance_hz`.

**`tls`** provides certificate paths. Note `verify_server` defaults to `false`;
set it to `true` only with a valid `ca_file`.

## Command reference

```
voip-utility [GLOBAL OPTIONS] <command> [command options]
```

Global options must come **before** the command: `-c/--config <file>` (`-` reads
JSON config from stdin), `--config-json <json>` (inline JSON config document,
overrides `-c`), `-l/--log-level <level>`, `-v/--verbose`, `-q/--quiet`,
`-j/--json` (JSONL event output), `--sip-port <n>` (local UDP SIP port, honored
by every command that runs a SIP stack, including `daemon`),
`--codecs <list>` (e.g. `"opus/48000/2,PCMU/8000/1"`), `-V/--version`,
`-h/--help`.

DTMF and redirect options, also global:

| Option | Default | Effect |
|---|---|---|
| `--dtmf-method <m>` | `rfc4733` | how digits are sent: `rfc4733` (RTP events), `inband` (tones mixed into the audio) or `info` (SIP INFO) |
| `--dtmf-duration <ms>` | 100 | per-digit length |
| `--dtmf-gap <ms>` | 100 | silence between in-band digits |
| `--dtmf-info-type <t>` | `dtmf-relay` | SIP INFO body: `application/dtmf-relay` or `application/dtmf` |
| `--detect-inband-dtmf` | off | also detect DTMF tones in the received audio |
| `--follow-redirects` | off | follow a 3xx to its first contact instead of ending the call |

`R` in a digit string is a hook flash (event 16 / `Signal=16`); it cannot be sent
in-band. RFC 4733 and SIP INFO digits are always received; in-band detection is a
Goertzel detector (twist and 6 dB per-group dominance checks, -36 dBFS floor,
digits of 40 ms or more).

### register — test account registration

```bash
voip-utility -c config.json register -a alice
voip-utility -c config.json register -a alice --unregister
```
`-a/--account` (omit for all enabled), `-t/--timeout <s>` (default 30),
`-u/--unregister`.

With `-j`, a `registration_result` object is emitted per account:
`{"type":"registration_result","account":"alice","success":true,"registered":true,"state":"registered"}`.

### call — place an outbound call

```bash
# basic
voip-utility -c config.json call -a alice -u sip:1002@pbx.example.com

# send DTMF, play a file, record, auto-hangup
voip-utility -c config.json call -a alice -u sip:1002@pbx.example.com \
  -d "123#" -p prompt.wav -r out.wav --hangup-after 10
```
`-u/--uri` (required), `-d/--dtmf <digits>`, `-D/--dtmf-delay <ms>` (before sending),
`-p/--play <wav>`, `-P/--play-delay <ms>`, `-r/--record <wav>`,
`-H/--hangup-after <s>`, `-t/--timeout <s>` (connect timeout).

With `-j`, in addition to the streaming events (`calling`, `call_connected`,
`dtmf_sent`, `call_disconnected`), a final consolidated `call_result` summary is
emitted so a script can read one object instead of correlating the stream:

```json
{"type":"call_result","success":true,"connected":true,"call_id":0,
 "remote_uri":"sip:1002@pbx","account":"alice","connect_time_sec":0.011,
 "duration_sec":2.7,"hangup_code":200,"codec":"PCMU/8000",
 "dtmf_sent":"123","dtmf_received":"9",
 "dtmf_events":[{"digit":"9","method":"inband","duration_ms":165}],
 "redirected_to":null,"recording":"out.wav"}
```

`dtmf_events` lists each received digit with the method it arrived by
(`rfc4733`, `inband`, `info`) and its duration (-1 when unknown).
`redirected_to` is the contact a followed 3xx sent the call to.

`receive` emits the same `call_result` summary.

### receive — wait for and answer calls

```bash
voip-utility -c config.json receive -a bob --auto-answer -r out.wav --timeout 60
```
`-A/--auto-answer`, `-R/--reject <code>` (reject with a 300-699 SIP status, e.g.
486 or 603, then exit), `-D/--answer-delay <ms>`, `-r/--record <wav>`, `-p/--play <wav>`,
`-d/--dtmf <digits>` (sent after answer), `-H/--hangup-after <s>`, `-t/--timeout <s>`
(0 = forever).

### analyze — analyze a WAV file

```bash
voip-utility analyze -b recording.wav      # detect beeps
voip-utility analyze -s recording.wav      # statistics (default with no flag)
```
`-b/--beeps` (list detected beeps + count), `-s/--stats` (frames, peak level,
average frequency). The file's sample rate is auto-detected. Only 16-bit mono PCM
WAV is supported; other formats are rejected. Exits 1 on a missing/unreadable file.

**Scripting mode:** add the global `-j/--json` flag to emit a single structured
`analysis` object on stdout (the human-readable report still goes to the log on
stderr), so scripts parse JSON instead of log text:

```bash
voip-utility -j analyze -b recording.wav 2>/dev/null
# {"type":"analysis","file":"recording.wav","sample_rate":8000,"beep_count":3,
#  "stats":{"peak_db":-24.1,"avg_frequency_hz":1000,...},
#  "beeps":[{"index":1,"start_sec":0.0,"duration_ms":256,"frequency_hz":1000,...}]}
```

### test — run a JSON test scenario

```bash
voip-utility -c config.json test -f my_test.json
```
Exit 0 = passed, 1 = failed. See [Automated testing](#automated-testing).

### daemon — run as a D-Bus service

```bash
voip-utility -c config.json daemon --session   # user/session bus (default)
voip-utility -c config.json daemon --system    # system bus
```
See [D-Bus daemon](#d-bus-daemon).

### interactive — REPL client of the daemon

```bash
voip-utility interactive           # connects to a running daemon
```
See [Interactive REPL](#interactive-repl).

## Automated testing

Test scenarios are JSON files run with `test -f`. A test drives both call legs
(caller and receiver) within one process, making a real call through your PBX and
verifying the results. Two formats are supported.

### Legacy test format

A caller and receiver each perform a list of actions; an `expect` block defines
pass/fail:

```json
{
  "name": "DTMF Test",
  "timeout": 30,
  "caller": {
    "account": "alice",
    "uri": "sip:1002@pbx.example.com",
    "timeout": 10,
    "actions": [
      {"action": "wait", "seconds": 1},
      {"action": "send_dtmf", "digits": "12345"},
      {"action": "hangup"}
    ]
  },
  "receiver": {
    "account": "bob",
    "auto_answer": true,
    "actions": [
      {"action": "expect_dtmf", "pattern": "12345", "timeout": 10}
    ]
  },
  "expect": { "connected": true }
}
```

Actions: `wait`, `send_dtmf`, `expect_dtmf`, `play_audio`, `record_audio`,
`expect_beeps`, `hangup`. `expect` fields: `connected`, `beep_count`.

### Step-based call-flow format

The recommended format for anything non-trivial. A test is an ordered list of
**steps**, each with its own pass/fail criteria and timing window — the test
fails on the first step that misses. A test uses this engine when it has a
top-level `"steps"` array (otherwise the legacy path runs, so old tests keep
working).

```json
{
  "name": "IVR flow",
  "timeout": 60,
  "caller":   { "account": "alice", "uri": "sip:8000@pbx.example.com" },
  "receiver": { "account": "bob", "auto_answer": true },
  "steps": [
    { "action": "make_call", "expect": "accepted", "timeout_ms": 10000 },
    { "action": "expect_state", "state": "connected", "max_ms": 5000 },
    { "action": "expect_audio", "min_level_db": -35, "min_duration_ms": 1500, "window_ms": 8000 },
    { "action": "send_dtmf", "digits": "1", "inter_digit_ms": 150 },
    { "action": "expect_beep", "count": 3, "frequency": 1000, "tolerance": 150,
      "cadence_ms": 1000, "cadence_tolerance_ms": 200, "window_ms": 10000 },
    { "action": "expect_hangup", "min_ms": 0, "max_ms": 30000 }
  ]
}
```

Each step may set `"role": "receiver"` to act on the receiver leg (default is the
caller).

| Step | Kind | Key parameters |
|------|------|----------------|
| `make_call` | imperative + outcome | `expect`: `accepted`\|`ringing`\|`rejected`, `timeout_ms` |
| `answer` / `hangup` | imperative | `code` (default 200) |
| `wait` | imperative | `seconds` |
| `send_dtmf` | imperative | `digits`, `inter_digit_ms`, `method`, `duration_ms` |
| `play_audio` / `record_audio` | imperative | `file` |
| `expect_state` | expectation | `state`: `connected`\|`ringing`\|`idle`, `min_ms`/`max_ms` |
| `expect_dtmf` | expectation | `pattern`, `timeout_ms` |
| `expect_beep` | expectation | `count`, `frequency`/`tolerance`, `cadence_ms`/`cadence_tolerance_ms`, `window_ms` |
| `expect_audio` | expectation | `min_level_db`, `min_duration_ms`, `window_ms` |
| `expect_hangup` | expectation | `min_ms`/`max_ms` |

`expect_beep` and `expect_audio` analyze the caller's received audio **live**
(during the call), so they detect what an IVR/announcement actually sends. With
`-j/--json`, per-step results are emitted as JSONL `step_started`/`step_completed`
events. See `docs/AUTOMATED_TESTING.md`, `examples/steps_ivr_test.json`, and
`tests/integration/steps/`.

## D-Bus daemon

Run voip-utility as a daemon and control it over D-Bus. It owns one SIP endpoint,
registers the configured accounts, and exposes call control plus live event
signals. Bus name `com.lce.VoipUtility` (change it with `daemon --bus-name`
to run several daemons on one bus), object `/com/lce/VoipUtility`, interface
`com.lce.VoipUtility.Manager`.

```bash
voip-utility -c config.json daemon --session &
busctl --user introspect com.lce.VoipUtility /com/lce/VoipUtility
```

**Methods** (`i` = call id, `s` = string, `b` = bool):

| Method | Signature | Purpose |
|---|---|---|
| `RegisterAccount(s)` | → `b` | (re)register an account by id |
| `MakeCall(s, s)` | → `i` | place a call (account, uri); returns call id or -1 |
| `Answer(i, i)` | → `b` | answer (call id, SIP code) |
| `Hangup(i, i)` | → `b` | hang up (call id, SIP code) |
| `SendDtmf(i, s)` | → `b` | send DTMF digits |
| `SendDtmfWith(i, s, s, i)` | → `b` | send by method (`""` = default) and per-digit ms (0 = default) |
| `PlayFile(i, s)` | → `b` | play a WAV into the call |
| `StartRecord(i, s)` / `StopRecord(i)` | → `b` | record the call |
| `ListCalls()` | → `a(isss)` | id, state, remote uri, account |
| `GetCall(i)` | → `bisssxxx` | found, id, state, remote, account, start/connect/end ms |
| `GetSipPort()` | → `q` | local UDP port the SIP transport is bound to |

**Signals:** `CallStateChanged(i,s)`, `IncomingCall(i,s,s)`, `DtmfReceived(i,s,s,i)` (id, digit, method, duration ms),
`BeepDetected(i,d,d,d)` (id, frequency, duration, level), `MediaLevel(i,d,b)`,
`CallEnded(i,i)`.

```bash
BUS="com.lce.VoipUtility /com/lce/VoipUtility com.lce.VoipUtility.Manager"
busctl --user call $BUS MakeCall ss alice sip:1002@pbx.example.com
busctl --user monitor com.lce.VoipUtility     # watch live events
```

See `examples/dbus_control_example.sh` and the `packaging/` directory for a
systemd unit and a system-bus policy file.

## Interactive REPL

`interactive` is a client of a running daemon. It prints live events
asynchronously while you type commands.

```bash
voip-utility -c config.json daemon --session &
voip-utility interactive
> call alice sip:1002@pbx.example.com
call id 0
> [event] call 0 -> calling
> [event] incoming call 1 from <sip:1001@pbx.example.com>
> answer 1
> dtmf 0 123#
> play 1 prompt.wav
> hangup 0
> quit
```
Commands: `call`, `answer`, `hangup`, `dtmf`, `play`, `record`, `stoprecord`,
`register`, `list`, `help`, `quit`.

## Peer-to-peer / codec testing

Two instances can call each other directly with **no PBX**, which is ideal for
verifying codec negotiation (no transcoding in the media path). Use accounts with
`"register": false` (added locally, not registered to a registrar) and give each
instance a distinct `--sip-port`.

```json
// caller.json (and callee.json, with a different id/username)
{ "accounts": [ { "id": "pa", "username": "pa", "server": "127.0.0.1",
                  "transport": "udp", "register": false, "enabled": true } ] }
```

```bash
# callee on port 5080, offering only PCMU
voip-utility -c callee.json --sip-port 5080 --codecs "PCMU/8000/1" \
  receive -a pb --auto-answer --hangup-after 5 &

# caller on port 5082, dialing the callee directly
voip-utility -c caller.json --sip-port 5082 --codecs "PCMU/8000/1" \
  call -a pa -u "sip:pb@127.0.0.1:5080" --hangup-after 2
```

When media becomes active, both sides log `Call N negotiated codec: <name>/<rate>`.
If the two sides offer no common codec, no media is established.

## Testing recipes

**Verify two extensions can call each other**
```bash
voip-utility -c config.json receive -a bob --auto-answer --hangup-after 5 &
voip-utility -c config.json call -a alice -u sip:1002@pbx.example.com --hangup-after 2
# exit 0 = connected
```

**Navigate / test an IVR** — dial the IVR, confirm the greeting plays, send a
key, confirm a beep, and that it hangs up (step format):
```json
"steps": [
  { "action": "make_call", "expect": "accepted" },
  { "action": "expect_audio", "min_level_db": -35, "min_duration_ms": 1500, "window_ms": 8000 },
  { "action": "send_dtmf", "digits": "1" },
  { "action": "expect_beep", "count": 1, "frequency": 1000, "window_ms": 6000 },
  { "action": "expect_hangup", "max_ms": 30000 }
]
```

**Verify DTMF end to end (both directions)** — caller→callee with the step format
(`send_dtmf` on the caller + `expect_dtmf` on the receiver), and callee→caller by
swapping the roles. Run with `test -f`.

**Detect a voicemail/announcement greeting** — `expect_audio` asserts sustained
audio above a level for a duration; a silent line fails it.

**Test codec negotiation** — see [Peer-to-peer](#peer-to-peer--codec-testing);
force a codec on each side and read the logged `negotiated codec`.

**Drive calls from a script** — start the daemon and use `busctl`/`dbus-send` or a
language binding to make calls and react to `BeepDetected`/`DtmfReceived`/
`CallStateChanged` signals (see `examples/dbus_control_example.sh`).

**Analyze a recording** — `voip-utility analyze -b recording.wav` reports the
detected beep count and frequencies; `-s` reports level/frequency statistics.

## Running the test suites

**Unit tests (no PBX):**
```bash
meson setup build -Dtests=true
meson test -C build
```
Covers the FFT analyzer (multi-rate), beep detector, config, test parser, event
bus, live media tap, the expectation evaluator, and the `analyze` command
(driven end to end with runtime-generated WAVs).

**Peer-to-peer self-test (no PBX, built binary):** the Python package can drive
two local instances against each other to exercise the whole stack — calls,
DTMF, media/analysis, codec negotiation, and the D-Bus daemon — with a positive
*and* a negative case per feature:
```bash
pip install -e python && voip-utility-selftest
```
See **[docs/TEST_COVERAGE.md](docs/TEST_COVERAGE.md)** for the full feature ×
test-surface coverage matrix, and **[python/README.md](python/README.md)** for
the Python bindings and pytest fixtures.

**Legacy JSON scenario suite (needs a PBX):**
```bash
./tests/run_test_suite.sh            # all
./tests/run_test_suite.sh --quick    # a subset
```

**Multi-instance integration suite (needs a PBX + `busctl`/`jq`):** spawns
separate instances that call each other, with a positive *and* a negative case
per feature — registration, connectivity, DTMF (both directions), live beep
detection, the step vocabulary, and peer-to-peer codec negotiation.
```bash
./tests/integration/run_integration.sh            # all scenarios
./tests/integration/run_integration.sh codec dtmf # selected
```

## Exit codes

| Code | Meaning |
|------|---------|
| 0 | Success / test passed |
| 1 | Error / test failed |

## Troubleshooting

- **Registration fails** — check server/port, credentials, and that UDP 5060 (or
  the TLS port) is reachable; run with `-v`.
- **No audio / wrong codec** — ensure a common codec with the peer (`--codecs`),
  and that WAV files are PCM 16-bit mono; check RTP ports aren't blocked.
- **DTMF not received**: add a short wait before sending; confirm the PBX and
  peer agree on the method (`--dtmf-method`), and pass `--detect-inband-dtmf`
  when the far end sends tones.
- **Beeps not detected** — lower `min_level_db` (e.g. -50), verify the recording
  isn't silence, and check `min_duration_sec` matches the beep length.
- **`SSL_get1_peer_certificate` link error** — PJSIP/OpenSSL version mismatch; see
  [BUILD.md](BUILD.md).

## License

MIT — see [LICENSE](LICENSE).
