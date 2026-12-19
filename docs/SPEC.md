# voip-utility — Feature Specification & Test Coverage

> **Status of this document.** This is a ground-truth specification derived from a
> full read of the source (`src/**`), the build files, the example/test JSON, and the
> shell runners — not from the README. Where the code and the existing docs disagree,
> the code wins and the discrepancy is called out. Every non-obvious claim carries a
> `file:line` citation.
>
> A recurring theme: several advertised features are **stubs, dead code, or parsed but
> never enforced**. Each such case is flagged inline and consolidated in
> [§10 Feature status](#10-feature-status-at-a-glance) and [§12 Known bugs](#12-known-bugs--discrepancies).

---

## 0. Addendum — implemented improvements

> The body of this document describes the tool **as audited**. The following
> changes have since been implemented and verified (host unit tests via
> `meson test`, plus live integration against the lab PBX). Sections below that
> describe the old behavior are retained for history; this addendum is the
> authority where they conflict.

**New capabilities**
- **Unit tests (Unity).** Host-side suite via `meson test` covering the analyzer
  (multi-rate), beep detector, config, test parser, event bus, media tap, and the
  expectation evaluator. Establishes the monorepo's first C unit-test convention
  (`subprojects/unity.wrap`, `tests/unit/`).
- **Dynamic sample rate.** `vu_analyzer_analyze_file_full` now returns the file's
  actual sample rate + framing (`vu_analysis_t`); `analyze` and the test engine
  use it instead of the old hardcoded 8000/16000 Hz. WAV reader now rejects
  non-16-bit/non-mono/non-PCM cleanly instead of mis-reading (§6.1/§6.4 fixed).
- **Thread-safe event bus** (`src/core/event_bus.c`) — mutex+condvar+eventfd
  queue feeding both the step engine and the daemon.
- **Live audio tap** (`src/core/media_tap.c`, repaired `audio_port.c`) — real-time
  FFT/beep analysis during a call, emitting `BEEP`/`MEDIA_LEVEL` events.
- **Event-driven step engine** — new `steps` JSON format with per-step pass/fail
  and timing (`condition_eval.c`, `action_executor.c` filled in; the three former
  stub modules are now real or removed). Legacy format still supported.
- **D-Bus daemon** (`daemon` command, `src/daemon/dbus_service.c`) and an
  **interactive REPL** D-Bus client (`interactive`). See README / AUTOMATED_TESTING.

**Bugs from §6 / §12 now fixed**
- Beep detector: `peak_level_db` is a real peak; trailing beep flushed
  (`vu_beep_detector_flush`); `first_beep_time_sec` sentinel corrected.
- Analyzer Nyquist off-by-one; sample-rate-for-timing divergence.
- Call: disconnected-slot reclamation; recorder/player leak on local hangup;
  `media_state` now set (so `vu_media_is_active()` works).
- Account: registration codes 300–399 no longer leave the account stuck.
- DTMF receive buffer race (mutex-guarded snapshot).
- Async-signal-safe signal handler (`sig_atomic_t`, no stdio in handler).
- Test engine now enforces the overall `timeout` and emits JSONL step events.
- README `--detect-beeps` corrected to `--beeps`; `interactive` implemented.

**Still open (not yet addressed):** the broader busy-poll→event-drain rewrite of
the legacy `wait_*` paths; TLS/SRTP *encryption* assertions in tests; the
remaining doc drifts catalogued in §12 beyond those listed above.

---

## 1. Overview

`voip-utility` is a command-line SIP endpoint built on **PJSIP/PJSUA 2.x**, intended for
automated telephony testing: registering against a PBX, placing and answering calls,
sending/verifying DTMF, playing and recording WAV audio, and detecting beeps via FFT.
It also ships a JSON-driven test engine that drives *both* legs of a call inside one
process and asserts pass/fail.

- **Language / build:** C11, Meson + Ninja (`meson.build`). Version `0.1.0`.
- **Hard dependencies:** PJSIP (static, built from source), OpenSSL 3.0+, ALSA, FFTW3
  (single precision `fftw3f`), cJSON, libsrtp2, uuid, pthreads. Opus and
  webrtc-audio-processing are optional (`meson.build:31-35`).
- **Binary:** `build/voip-utility`.

### 1.1 Invocation model

```
voip-utility [GLOBAL_OPTIONS] <COMMAND> [COMMAND_OPTIONS]
```

Global options are parsed with `getopt_long(argc, argv, "+c:l:jvqhV", …)` (`cli.c:260`).
The leading `+` makes parsing **stop at the first non-option token**, so global options
**must precede the command**. Consequently `voip-utility register -v` treats `-v` as a
(silently ignored) register option, not the global verbose flag.

---

## 2. Architecture

```
src/
├── main.c              Entry point, signal handling, dispatch
├── cli/                Argument parsing + one file per subcommand
├── core/               PJSUA wrapper: sip_ua, account, call, dtmf, media
├── audio/              analyzer (FFT) + beep_detector  [+ 3 stub files]
├── config/             JSON config load/save
├── test/               test_parser + test_engine  [+ 3 stub files]
└── util/               error, log, json_output, time_util
```

**Modules that are stubs / dead code** (compiled but with no functional callers — verified
by grep):

| File | State |
|---|---|
| `src/test/action_executor.c` | Stub struct + create/destroy only; no callers |
| `src/test/condition_eval.c` | Stub; evaluation is actually inline in `test_engine.c` |
| `src/test/event_system.c` | Stub `{int placeholder;}`; no event queue exists |
| `src/audio/audio_port.c` | **Does not compile against current headers** (calls `vu_analyzer_process`/`vu_audio_analysis_t` which don't exist; 3-arg `vu_beep_detector_process` vs 6-arg prototype). Never instantiated; not in the meson source list |
| `src/audio/player.c` | No-op stub — `vu_player_start` only sets a flag; `TODO: Implement with PJMEDIA WAV player` (`player.c:38-45`) |
| `src/audio/recorder.c` | Standalone WAV writer, **not used by the call path** (calls use PJSUA's own recorder in `core/media.c`) |

> Note: `audio_port.c`, `player.c`, `recorder.c` are **not** in `meson.build`'s source
> lists (`meson.build:163-166` compiles only `analyzer.c` + `beep_detector.c`), so their
> non-compiling/stub state does not break the build — they are simply orphaned.

### 2.1 Startup sequence (`main.c:26-124`)

1. `vu_log_init`. 2. `vu_cli_parse` → on failure print error, **exit 1**.
3. `help`/`version` short-circuit, **exit 0**. 4. Configure logging; init JSON output if `-j`.
5. `vu_config_load`. 6. Install `SIGINT`/`SIGTERM` handlers (set `g_running=0`).
7. Dispatch to the subcommand.

> **Config-load fatality is asymmetric** (`main.c:74-79`): a malformed/unreadable config
> is fatal **only if `-c` was given**. A broken config at a *default* search path is
> silently ignored and built-in defaults are used.

> **Signal handler is not async-signal-safe** (`main.c:19-24`): it calls `VU_LOG_INFO`
> (→ `fprintf`/mutex) from the handler, and `g_running` is `volatile int`, not
> `sig_atomic_t`.

---

## 3. CLI Reference

### 3.1 Global options (`cli.c:171-182`)

| Short | Long | Arg | Default | Notes |
|---|---|---|---|---|
| `-c` | `--config` | path | search default locations | See §4.1 |
| `-l` | `--log-level` | string | config `log_level` → else `info` | Unknown value silently → `info` (`log.c:102-114`) |
| `-j` | `--json` | — | false | Enables JSONL event stream (§7) |
| `-v` | `--verbose` | — | false | Forces log level DEBUG |
| `-q` | `--quiet` | — | false | Forces log level ERROR |
| — | `--sip-port` | int | 0 (auto) | **UDP transport only** — see §12 |
| — | `--codecs` | csv | null (all) | e.g. `opus/48000/2,PCMU/8000/1`; `call`/`receive`/`test`/`daemon` |
|  | `--dtmf-method` | string | `rfc4733` | `rfc4733`\|`inband`\|`info` (aliases `rfc2833`, `rtp`, `audio`, `sip_info`) |
|  | `--dtmf-duration` | int ms | 100 | 1..10000 |
|  | `--dtmf-gap` | int ms | 100 | silence between in-band digits |
|  | `--dtmf-info-type` | string | `dtmf-relay` | `dtmf-relay`\|`dtmf` |
|  | `--detect-inband-dtmf` |  | false | run the in-band detector on received audio |
|  | `--follow-redirects` |  | false | accept 3xx and re-target (`PJSIP_REDIRECT_ACCEPT_REPLACE`) |
| `-h` | `--help` | — | — | |
| `-V` | `--version` | — | — | |

Log-level precedence (`main.c:55-84`): `--verbose` > `--quiet` > `--log-level` > config.
All numeric options use `atoi` with **no validation** — `--timeout abc` → `0`, negatives accepted.

**Commands and aliases** (`cli.c:142-164`): `register`/`reg`, `call`, `receive`/`recv`,
`test`, `interactive`/`repl`, `analyze`, `help`, `version`. No command → help, exit 0.

### 3.2 `register` (`cmd_register.c`)

| Short | Long | Default |
|---|---|---|
| `-a` | `--account` | all enabled accounts |
| `-t` | `--timeout` | 30 s |
| `-u` | `--unregister` | false |

Registers one account (`-a`) or all enabled accounts. Single-account failure → exit 1;
**bulk-registration failures only warn and still exit 0** (`cmd_register.c:83-86`).
`--unregister` for all accounts produces no output and no JSON.
Honors `--sip-port`; `--codecs` does not apply.

### 3.3 `call` (`cmd_call.c`)

| Short | Long | Default | |
|---|---|---|---|
| `-a` | `--account` | first account | |
| `-u` | `--uri` | — | **required** |
| `-r` | `--record` | — | Records **remote→local** audio only (§6.1) |
| `-p` | `--play` | — | Plays file into the call |
| `-d` | `--dtmf` | — | |
| `-D` | `--dtmf-delay` | 500 ms | Delay before sending DTMF |
| `-P` | `--play-delay` | 0 ms | If >0, play happens *after* DTMF |
| `-t` | `--timeout` | 60 s | Call-**connect** timeout only |
| `-H` | `--hangup-after` | 0 (wait for remote/Ctrl+C) | |

Flow: resolve account → init UA (+TLS, +`--sip-port`, +`--codecs`) → register and wait
**hardcoded 30 s** (`cmd_call.c:98`, *not* `-t`) → make call → wait connect (`-t`) →
optional record/play/DTMF → wait/hangup with code 200.

> `vu_call_opts_t.auto_answer` exists (`cli.h:55`) but no flag binds to it — dead field.
> The `call_disconnected` JSON event hardcodes `code:200`/`reason:"Normal"` regardless
> of the real cause (`cmd_call.c:190`).

### 3.4 `receive` (`cmd_receive.c`)

| Short | Long | Default |
|---|---|---|
| `-a` | `--account` | first account |
| `-t` | `--timeout` | 0 (wait forever) |
| `-A` | `--auto-answer` | false |
| `-D` | `--answer-delay` | 0 ms |
| `-r` | `--record` | — |
| `-p` | `--play` | — |
| `-d` | `--dtmf` | — (sent after hardcoded 500 ms) |
| `-H` | `--hangup-after` | 0 |

> **Without `-A`, incoming calls are never answered**, so the wait loop can never observe
> a connected call — the command always ends in timeout/Ctrl+C.
> With `-t 0`, Ctrl+C before any call connects **exits 0** (`cmd_receive.c:165-171`) — a
> "no calls received" run is indistinguishable from success.

### 3.5 `test` (`cmd_test.c`)

| Short | Long | Default | |
|---|---|---|---|
| `-f` | `--file` | — | **required** |
| `-o` | `--output` | — | **parsed, never used** |
| `-s` | `--stop-on-fail` | — | **parsed, never used** |

Loads and runs a JSON test (§8). Exit 0 = pass, 1 = fail/error. `--sip-port`/`--codecs`
are applied to the engine's UA via `vu_test_engine_set_ua_options()`.

### 3.6 `analyze` (`cmd_analyze.c`)

| Short | Long | | |
|---|---|---|---|
| `-b` | `--beeps` | | Beep detection |
| `-D` | `--dtmf` | | **"not yet implemented"** no-op (`cmd_analyze.c:122`) |
| `-s` | `--stats` | | Default if neither `-b`/`-D` given |
| | `<file>` | | positional WAV, **required** |

> **The README documents `--detect-beeps`, which does not exist** — the real flag is
> `-b`/`--beeps`, so the README's analyze example fails outright.
> `analyze` **always exits 0** once the file parses (it never fails on "no beeps"), so it
> cannot gate a script. It **hardcodes an 8000 Hz sample rate** (`cmd_analyze.c:92-94`)
> while every example config and the test engine use 16000 — beep durations/timestamps
> come out **2× wrong** on 16 kHz files. No `-j`/JSON support.

### 3.7 `interactive` / `repl` (`cmd_interactive.c`) — **stub, undocumented**

Prints two INFO lines ("Interactive mode not yet implemented" / "Coming soon…") and
returns 0. It initializes no UA, reads no config, and its parsed `-a/--account` is never
used. Under `-q` it produces no output at all and still exits 0. Its `-h` help advertises
a full REPL (`register`/`call`/`hangup`/`dtmf`/`record`/`play`/`status`/`quit`) that does
not exist.

---

## 4. Configuration Schema

### 4.1 Discovery (`config.c:228-363`)

With `-c`: used directly; missing file → error. Without `-c`, first existing of:
`./voip-utility.json`, `$HOME/.config/voip-utility/config.json`, `/etc/voip-utility/config.json`;
none found → defaults, `VU_OK`. Max file size 10 MB. Max **8** accounts (`VU_MAX_ACCOUNTS`).

### 4.2 Root keys

| Key | Type | Default | Consumed? |
|---|---|---|---|
| `accounts` | array | `[]` | Yes |
| `audio` | object | see §4.4 | **No — entirely dead** |
| `beep_detection` | object | see §4.5 | Yes (`analyze`, test engine) |
| `tls` | object | see §4.6 | Yes |
| `recordings_dir` | string | `"."` | **No** |
| `tests_dir` | string | `"."` | **No** |
| `log_level` | string | `"info"` | Yes |
| `json_output` | bool | false | **No** (only the `-j` flag works) |

### 4.3 `accounts[]` (`config.c:129-179`)

**Required** (missing → account silently skipped with a warning, *not* fatal): `id`,
`username`, `server`.

**Optional:** `password` (`""`), `realm` (`""`), `display_name` (`""`), `proxy` (`""`),
`auth_id` (`""`), `port` (5060), `transport` (`"udp"`), `use_sips`
(default = `transport=="tls"`), `srtp` (`"disabled"`), `reg_timeout_sec` (3600),
`reg_retry_interval_sec` (30), `enabled` (true).

- `transport`: `tcp`/`tls` recognized (case-insensitive); **anything else, including
  typos, → UDP** (`config.c:101-107`).
- `srtp`: `optional` / `mandatory`|`required`; else disabled (`config.c:119-126`).
- **Validation is essentially nil**: no port-range check, no id-uniqueness check on load
  (duplicates accepted; first match wins), no "TLS implies cert" or "verify_server
  implies ca_file" check.

### 4.4 `audio` — **dead** (`config.c:315-323`)

`sample_rate` (16000), `frame_duration_ms` (20), `default_codec` (`"PCMU"`). Nothing
outside `config.c` reads these; `analyze` hardcodes 8000 Hz instead.

### 4.5 `beep_detection` (`config.c:326-334`)

| Key | Code default | Header-comment default | `config.h` comment matches? |
|---|---|---|---|
| `min_level_db` | **-40.0** | -20 | ❌ |
| `min_duration_sec` | **0.05** | 0.2 | ❌ |
| `max_duration_sec` | **5.0** | 0.6 | ❌ |
| `target_freq_hz` | 0 (any) | 0 | ✅ |
| `freq_tolerance_hz` | 50.0 | 50 | ✅ |
| `gap_duration_sec` | 0.1 | 0.1 | ✅ but **never read anywhere** |

> Three different default sets exist across `config.h` comments, `config.c` code, the
> README, and the `examples/*.json`. `gap_duration_sec` is loaded and saved but no
> gap/debounce logic consumes it.

### 4.6 `tls` (`config.c:337-346`)

`ca_file` (`""`), `cert_file` (`""`), `key_file` (`""`), **`verify_server` (default
`false`)**. These four are the *only* config fields propagated into the SIP UA.

> `vu_config_save` / `vu_config_add_account` / `vu_config_remove_account` /
> `vu_config_find_account_const` have **no callers** — dead code.

---

## 5. SIP / VoIP Core

### 5.1 UA lifecycle (`sip_ua.c`)

Singleton `g_ua`. Init (`sip_ua.c:52-210`): `pjsua_create` → configure → wire callbacks
(`on_reg_state`, `on_incoming_call`, `on_call_state`, `on_call_media_state`,
`on_dtmf_event`) → `pjsua_init` → create transports → optional null sound device →
`pjsua_start`.

Hardcoded media config (`sip_ua.c:94-97`): **clock rate 16000**, snd clock 16000, **VAD
off**, **echo cancellation off**. Thread counts unset (PJSUA default = 1 worker). No STUN/
ICE/TURN/NAT config anywhere. **`rtp_port_start`/`rtp_port_count` (default 4000/100) are
defined but never used** — accounts use `rtp_cfg.port = 0` (auto).

> `vu_ua_poll` does **not** drive the PJSIP event loop — it only sleeps; PJSUA's own
> worker thread processes events. This means all the `wait_*` helpers busy-poll shared
> state written by a different thread (§12, thread-safety).

### 5.2 Transports & selection

All three transports are always attempted on `0.0.0.0`:

- **UDP** — port = `--sip-port`/config; failure is **fatal**.
- **TCP** — auto port; failure non-fatal.
- **TLS** — auto port; failure non-fatal; **always created even without certs**
  (RingCentral use case, `sip_ua.c:143-146`).

Per-account selection (`account.c:214-249`): TCP falls back to UDP if unavailable; **TLS
is a hard error** if the TLS transport failed to init; else UDP.

### 5.3 TLS specifics (security-relevant)

- **Method pinned to `PJSIP_TLSV1_2_METHOD`** (`sip_ua.c:153`) — TLS 1.2 specifically,
  not "1.2+"; TLS 1.3 is not selected.
- Cert/CA/key set only if the config string is non-empty; all optional.
- **`verify_server` defaults to `false`** (`sip_ua.c:47`, config default `config.c:82`) →
  the client accepts **any** server certificate ⇒ **no MITM protection by default.** This
  is an intentional carrier-compatibility choice but is the key security posture to note.
- `verify_client` always false (this is a client).
- **SIPS vs `;transport=tls`** (`account.c:155-172`): controlled by `use_sips`. TLS+`use_sips`
  → `sips:` scheme; TLS+`!use_sips` → `sip:…;transport=tls` (RingCentral rejects `sips`
  with 416). SRTP secure-signaling flag is set when transport is TLS.

### 5.4 Accounts (`account.c`)

Registration builds identity + registrar URIs, sets a single digest credential with realm
= configured realm or `"*"`, and **auth username = `auth_id` if set, else `username`**
(supports RingCentral-style separate auth IDs). Outbound `proxy` (if set) → `proxy_cnt=1`,
scheme-prefixed if needed. `pjsua_acc_add(…, PJ_TRUE, …)` makes it the default account and
triggers registration.

> Reg-state mapping (`account.c:373-381`): 2xx → REGISTERED, ≥400 → FAILED, **300–399
> leaves the account stuck in REGISTERING** (→ `wait_registration` times out rather than
> reports failure). The app-facing `on_reg_state` callback is passed empty account-id and
> reason strings (`sip_ua.c:367`). `proxy_uri` is a shared `static char[512]`
> (`account.c:185`) — latent multi-account hazard.

### 5.5 Calls (`call.c`)

Max **4** concurrent calls. Outbound: `find_free_slot` → append `;transport=…` →
`pjsua_call_make_call`. Inbound: core fires the app callback only; the **app layer**
(`cmd_receive.c`, `test_engine.c`) calls `vu_call_on_incoming`, which auto-rejects with
**486 Busy** when no slot is free. Auto-answer and answer-delay are implemented in the app
layer, not core. Hangup sends a caller-supplied SIP code.

> **Two significant defects:**
> 1. **Disconnected slots are never reclaimed** (`find_free_slot` requires
>    `state==NULL`, but disconnected calls stay `DISCONNECTED`). After 4 calls the manager
>    permanently reports "no free slots" / rejects inbound with 486.
> 2. **Local hangup leaks media** — `vu_call_hangup` invalidates `pjsua_id` *before*
>    hangup, so the `DISCONNECTED` callback's recorder/player cleanup can't find the call
>    (`call.c:153-177`). Cleanup only runs when disconnect originates from the peer.
> Also: `vu_call_on_media_state` is **never called**, so `media_state` is never set to
> ACTIVE and **`vu_media_is_active()` always returns false** (`call.c:331-357`,
> `media.c:212-216`).

### 5.6 DTMF (`dtmf.c`)

Methods: RFC 4733 (default), in-band, SIP INFO, chosen per process by
`--dtmf-method` and per send by the `send_dtmf` step `method` or `SendDtmfWith`.

- RFC 4733: `pjsua_call_send_dtmf` with the whole digit string.
- In-band (`dtmf_media.c`): a per-call `pjmedia_tonegen` port on the conference
  bridge, connected to the call's slot; `gap_ms` is the silence between digits.
- SIP INFO: one INFO per digit, `application/dtmf-relay` (`Signal=`/`Duration=`)
  or `application/dtmf`.
- `R` is hook flash (event 16, `Signal=16`); rejected for in-band.

Receive: `on_dtmf_event` reports RFC 4733 digits at event start and fills in the
duration from the end event. SIP INFO (both body types) is parsed in
`on_call_tsx_state` rather than by pjsua, which reads only the first character
of `Signal` and ignores `application/dtmf`. With `--detect-inband-dtmf`
a detector port (`audio/dtmf_detector.c`: Goertzel, 25.6 ms window, 12.8 ms hop,
twist <= 8 dB, each tone 6 dB above the rest of its group, -36 dBFS floor, two
agreeing windows to start, two misses to end) is attached when media goes active.
All three feed `vu_call_on_dtmf_digit`, which keeps the digit, method and duration
per call (64 digits).

Matching (`vu_call_wait_dtmf`, `call.c:426-462`): **`strstr` substring** match on the
accumulated buffer (buffer is never auto-cleared, so stale digits can satisfy a later
pattern). Note the *test engine* uses a different rule — see §8.4.

### 5.7 Media (`media.c`)

- **Recording:** PJSUA recorder; connects **`call.conf_slot → recorder` only** — i.e.
  records **remote→local** audio; the transmitted/local side is not recorded.
- **Playback:** PJSUA player; `loop=true` loops, `loop=false` plays once (correct despite
  the inverted-looking flag). **Only one player per call** — a second `play_file` leaks
  the first (no guard, unlike recording).
- **Codec filter** (`sip_ua.c:212-268`): disable all, then re-enable each `--codecs` entry
  in descending priority so spec order = preference. Unavailable codecs warned+skipped.
  Spec truncated at 256 bytes.
- `vu_media_connect_analysis` / `disconnect_analysis` are **stubs** — analysis of live
  media is not wired; all beep analysis is **offline on recorded WAV files**.
- Null audio device (`use_null_audio`, default true) so no real sound hardware is touched.

---

## 6. Audio Analysis

Only `analyzer.c` (FFT) and `beep_detector.c` are functional. Analysis runs offline over
WAV files.

### 6.1 WAV reading (`analyzer.c:200-315`)

- Validates RIFF/WAVE and requires `fmt `+`data`+non-zero `bits_per_sample`, but **never
  checks `audio_format`** — a float/A-law/ADPCM file is misread as int16 PCM.
- **16-bit PCM only** despite parsing `bits_per_sample` (sample reads hardcode `int16_t`).
- **Mono only** — no deinterleaving; stereo offset stepping ignores `num_channels`.
- Little-endian host assumed (no byte-swaps). No RIFF pad-byte handling (odd-sized chunks
  misalign the parser).
- Frames = `fft_size` with 50% overlap (hop = `fft_size/2`).

### 6.2 FFT (`analyzer.c:95-146`)

- FFT size default **512** (must be power of two). Real-to-complex FFTW, `FFTW_ESTIMATE`,
  **Hann window**.
- Peak search scans bins `1..fft_size/2-1` — **excludes DC (intended) and the Nyquist bin
  (off-by-one)**. No sub-bin interpolation, so resolution = `sample_rate/fft_size`
  (15.6 Hz @8 k, 31.25 Hz @16 k).
- `magnitude_db = 20·log10(peak/(fft_size/2))` is a **relative** magnitude, **not dBFS**
  (a 0 dBFS Hann-windowed tone reads ≈ −6 dB). This is what `min_level_db` is compared
  against — so `min_level_db` conflates spectral-peak magnitude with signal level. The
  true-RMS `calculate_level` and `SILENCE_THRESHOLD_DB=-60` are **dead** in the beep path.

### 6.3 Beep detection (`beep_detector.c`)

State machine over frames: a frame is a "tone" if `valid && (target_freq disabled OR
|freq−target|≤tolerance)`. Enter beep on first tone, accumulate mean freq/level, close on
first non-tone; emit if `min_duration ≤ dur ≤ max_duration`. Count = `valid_beep_count`;
reported frequency = `beeps[0].frequency_hz`.

> Defects: `peak_level_db` is actually the **average** (`beep_detector.c:103`);
> `gap_duration_sec` unimplemented (one dropped frame splits/ends a beep); a beep still
> active at end-of-stream is **never emitted** (no flush); `first_beep_time_sec==0`
> sentinel breaks if the first beep starts at t=0.

### 6.4 Sample-rate divergence (important)

The file's real rate is honored for *frequency* inside `analyze_file`, but the **time axis
(durations) uses a hardcoded rate that differs by call site**: `analyze` uses **8000 Hz**
(`cmd_analyze.c:92-94`), the test engine uses **16000 Hz** (`test_engine.c:369-375`).
Neither reads the actual file rate for timing, so beep durations are wrong whenever the
file rate differs from the assumed one.

---

## 7. JSON output (`json_output.c`)

A complete, thread-safe **JSONL** emitter (one compact object per line). Every event has
`type`, `timestamp`, `timestamp_str`. Event types: `registering`, `registered`,
`registration_failed`, `unregistered`, `calling`, `call_ringing`, `call_connected`,
`call_disconnected`, `incoming_call`, `dtmf_sent`, `dtmf_received`, `beep_detected`,
`audio_started`, `audio_stopped`, `test_started`, `step_started`, `step_completed`,
`test_completed`.

> **The test engine emits none of these** — the `test_*`/`step_*`/`beep_detected`/`audio_*`
> constructors have **zero callers**. JSON events are produced only by the interactive
> commands (`cmd_call`, `cmd_register`, `cmd_receive`). In `test` mode there is no
> machine-readable output beyond the exit code; `cmd_test` never even reads the detailed
> `vu_test_result_t`.

---

## 8. Test Framework (JSON-driven)

### 8.1 Schema (`test_parser.c`)

**No key is ever hard-required; every field defaults.** Malformed actions are silently
dropped. Actions capped at 32.

Top level: `name` (`"Unnamed Test"`), `description` (`""`), `timeout` (60, **never
enforced**), `caller`, `receiver`, `expect`.

Role (`caller`/`receiver`): `account` (`""`), `uri` (caller-only; the dialed target),
`auto_answer` (receiver-only), `timeout` (30; **only `caller.timeout` is used**),
`actions[]`.

`expect`: `connected` (default **true**, even if the whole object is absent),
`beep_count` (0), `beep_frequency` (0, **parsed but never checked**).

### 8.2 Actions (`test_engine.c:131-190`)

| Action (aliases) | Params | Behavior |
|---|---|---|
| `wait` | `seconds` (1.0) | Poll-sleep |
| `send_dtmf` | `digits` (`""`), `timeout` (unused), `method`, `duration_ms` | `vu_dtmf_send` |
| `expect_dtmf` | `pattern` (`""`), `timeout` (unused) | **No-op at exec**; checked post-call |
| `play_audio`/`play` | `file`, `loop` | `vu_media_play_file` |
| `record_audio`/`record` | `file` | `vu_media_start_recording` |
| `expect_beeps` | `count` (1), `frequency` (0) | **Fully dead** — no-op at exec, and its params are never read post-call (post-call uses `expect.beep_count` instead) |
| `hangup` | `code` (200) | `vu_call_hangup` |

### 8.3 Execution model (`test_engine.c:192-474`)

**Single-threaded, single-process, one PJSUA instance.** Global singleton `g_engine` (only
one test at a time). Receiver account added first (`accounts[0]`), caller second. Register
both (hardcoded **10 s** each). Caller places the call; wait connect up to
`caller.timeout`. **The call connects only if `receiver.auto_answer==true`** (there is no
answer action). Actions are **not interleaved**: all receiver actions run to completion,
then all caller actions, then a 500 ms settle. The declared top-level `timeout` provides
**no watchdog** — a hung test is bounded only by the per-call connect timeout.

### 8.4 Evaluation (`test_engine.c:403-446`) — the only things actually asserted

1. **`connected`** — must match `expect.connected` (both directions checked).
2. **`beep_count`** — exact `==`, only if `expect.beep_count > 0`. Analysis runs over the
   **first `record_audio` in the *receiver's* actions** only, assuming **16000 Hz**.
3. **receiver `expect_dtmf`** — **prefix** match (`strncmp` over pattern length), so extra
   trailing digits pass. (Note this differs from the core `strstr` substring rule in §5.6.)

Not evaluated: `expect.beep_frequency`, `caller`-side received DTMF, caller-side
recordings, top-level `timeout`, the `expect_beeps` action.

---

## 9. Build & Test Wiring

- `meson_options.txt`: `tests` (default true), `examples` (default true).
- `meson.build:229-231`: `if get_option('tests') → subdir('tests')`, but
  **`tests/meson.build` defines no `test()` targets** — it only lists sources behind a
  "would be added here once we have a test framework" comment. **`meson test`/`ninja test`
  run nothing** (confirmed: `build/meson-info/intro-tests.json` is `[]`). **There are no
  compiled unit tests for any module.**
- All actual testing is out-of-band shell scripts driving the binary against a **live
  Asterisk PBX** (default `192.168.10.10`).

### 9.1 Runner (`tests/run_test_suite.sh`)

Discovers all `tests/*.json` (17 files: 01–16 + `beep_test.json`; **does not** run
`17_tls_negative_tests.sh`). One `voip-utility … test -f` process per test, run
sequentially with `sleep 3` between. **Pass = exit 0 AND stdout matches
`grep "Test.*passed"`** — a text-scrape on top of the exit code. Flags: `--list`,
`--verbose`, `--json` (shell-level summary, separate from the utility's own JSON),
`--stop-on-fail`, `--quick` (tests 01–05), numeric/name selection (substring match — `1`
matches many files). **No wall-clock timeout wrapper** → real hang risk. Requires `jq`,
the built binary, and a config generated by `setup_test_env.sh` from
`testing/config/environment.json`.

### 9.2 TLS negative tests (`tests/17_tls_negative_tests.sh`)

The **only** test that asserts a genuine security property: it rewrites the config to
**downgrade** the medium (6050) and strict (6070) extensions to plain UDP and asserts the
PBX **rejects** their `register` (non-zero exit), with an open UDP account (6010) as a
positive control. It verifies *rejection*, not encryption, depends entirely on Asterisk
enforcing tiers by extension range, and is not wired into the main runner.

---

## 10. Feature status at a glance

| Feature | Status |
|---|---|
| SIP register (UDP/TCP/TLS) | ✅ Works |
| Outbound call | ✅ Works |
| Inbound / auto-answer | ✅ Works (answer logic is in app layer, not core) |
| DTMF send (RFC 4733 / in-band / SIP INFO) | ✅ Works |
| DTMF in-band detection | ✅ Works (`--detect-inband-dtmf`) |
| DTMF receive / buffer / match | ✅ Works (substring in core, prefix in test engine) |
| Audio playback into call | ✅ Works (via `core/media.c`; `audio/player.c` is a dead stub) |
| Audio recording (remote→local) | ✅ Works |
| FFT frequency analysis | ⚠️ Works but Nyquist off-by-one, no interpolation, not dBFS |
| Beep detection (count) | ⚠️ Works; gap logic, trailing-beep flush, peak-level all broken |
| Beep frequency assertion | ❌ Parsed, never checked |
| TLS transport | ✅ Works; **verify_server defaults false (MITM-open)** |
| SRTP | ✅ Config path works; no test asserts encryption occurred |
| Outbound proxy / auth ID / SIPS | ✅ Implemented (RingCentral); untested |
| Codec selection (`--codecs`) | ✅ `call`/`receive` only; untested |
| `--sip-port` | ⚠️ UDP transport only |
| `analyze` command | ⚠️ Stats/beeps work; DTMF no-op; hardcoded 8 kHz; always exits 0 |
| `interactive`/`repl` | ❌ Stub — prints "not implemented", exits 0 |
| JSON output (`-j`) | ⚠️ Works for call/register/receive; **not** in `test` mode |
| Test engine | ✅ Works; asserts only connected + beep_count + receiver expect_dtmf |
| `condition_eval` / `event_system` / `action_executor` | ❌ Empty stubs |
| Compiled unit tests | ❌ None (meson builds zero test targets) |

---

## 11. Test Coverage Assessment

### 11.1 Coverage matrix

Legend: ✅ covered · ⚠️ partial/weak · ❌ not covered.

| Feature | Status | Gap |
|---|---|---|
| SIP register | ✅ | Every JSON test + `17_*.sh` |
| Outbound call / connect | ✅ | All JSON tests assert `connected` |
| Inbound (auto-answer) | ⚠️ | Only as the receiver leg; standalone `receive`, manual-answer, answer-delay untested |
| DTMF send | ✅ | 02,03,07,08,10,11,16 |
| DTMF receive/expect | ⚠️ | Caller→receiver only; **receiver→caller never asserted** (03); A–D digits never tested |
| Audio playback | ✅ | 04–10,13–15 |
| Audio recording | ✅ | But only the first receiver recording is analyzed |
| Beep count | ✅ | Incl. the one true negative test (12 → 0 beeps) |
| **Beep frequency / FFT accuracy** | ❌ | `beep_frequency` never asserted; 06's 800/1200 Hz goal only checks count=2; no unit tests on analyzer/detector |
| UDP transport | ✅ | Default for 01–13 |
| TLS transport | ⚠️ | 14–16 exercise the config path, but **no test asserts TLS was actually used** — a UDP fallback that still connected would pass |
| SRTP / encryption | ⚠️ | 15/16 config path only; **no assertion media was encrypted** |
| SIPS scheme | ⚠️ | Used in URIs; success is the only signal |
| Outbound proxy | ❌ | RingCentral example only (not run) |
| Auth ID | ❌ | RingCentral example only |
| `--codecs` | ❌ | No test passes it |
| `--sip-port` | ❌ | Untested |
| Config parsing | ⚠️ | Exercised indirectly; no unit test; malformed/round-trip paths untested |
| Utility JSON output | ⚠️ | Runner's `--json` ≠ utility's `-j`; the latter is unvalidated |
| `interactive` | ❌ | Stub; nothing to test |
| `analyze` command | ❌ | No automated test invokes it |
| Standalone `call` subcommand | ❌ | Only exercised inside the test engine |
| Non-200 hangup codes | ❌ | Every test hangs up 200 |
| `expect.connected:false` path | ❌ | No test exercises the expected-disconnect branch |

### 11.2 Test quality issues

1. **`beep_frequency` is decorative** — declared in 04,05,07,08,13,14,15,`beep_test` but
   never evaluated. A wrong-frequency tone still passes.
2. **No master timeout** — top-level `timeout` unenforced by engine and no `timeout`
   wrapper in the runner → CI hang risk.
3. **"Bidirectional" tests test one direction** — 03 (DTMF `456` reverse never asserted)
   and 09 (caller's recording never analyzed) would pass with the reverse path broken.
4. **TLS/SRTP tests assert no security property** — silent downgrade to UDP still passes.
   Only `17_*.sh` checks real security behavior, and it's outside the main runner.
5. **Hardcoded environment** — server IP `192.168.10.10` in every test `uri`; extensions
   and tier ranges must match `environment.json` *and* the Asterisk dialplan. No mock;
   a live, specifically-configured PBX is mandatory.
6. **Dead examples** — `examples/*.json` reference `ext6003/6004/6005` that don't exist in
   `examples/config.json` → they fail account lookup.
7. **`beep_test.json`** duplicates test 05.
8. **Pass detection is a log text-scrape** coupled to exact wording in `test_engine.c:464`.
9. **No unit tests** — highly testable pure code (FFT, beep state machine, DTMF buffer,
   config parse/serialize) has zero isolated coverage; every regression can only surface
   as a full PBX-in-the-loop failure.

### 11.3 Highest-value coverage gaps to close

1. **Assert transport/encryption** for the TLS/SRTP tests (parse SIP/SDP or PJSUA call
   info) — today they prove nothing about security.
2. **Assert beep frequency** — wire `expect.beep_frequency` into evaluation and give 06
   real per-tone frequency checks.
3. **Unit-test the DSP** — analyzer + beep detector against synthesized WAVs at both 8 k
   and 16 k, which would immediately surface the sample-rate divergence in §6.4.
4. **Cover the reverse direction** for the "bidirectional" tests.
5. **Enforce a master timeout** (engine watchdog and/or `timeout` in the runner).

---

## 12. Known bugs & discrepancies (consolidated)

**Correctness / behavior**

- Disconnected call slots never reclaimed → 4-call ceiling then permanent failure (`call.c:60-69`).
- Local hangup leaks recorder/player (pjsua_id invalidated before hangup) (`call.c:153-177`).
- `vu_call_on_media_state` never called → `media_state` never ACTIVE → `vu_media_is_active()` always false (`call.c:331-357`).
- Reg states 300–399 leave account stuck in REGISTERING (`account.c:373-381`).
- Second `play_file` on a call leaks the first player (`media.c:130-187`).
- `--sip-port` affects UDP only; TCP/TLS hardcoded to auto (`sip_ua.c:129,150`).
- `rtp_port_start`/`rtp_port_count` config never applied (`sip_ua.c`; `account.c:200`).
- App-facing `on_reg_state` gets empty account-id/reason (`sip_ua.c:367`).
- DTMF `gap_ms` ignored; INBAND unimplemented (`dtmf.c`).
- `call`/`receive` register-wait hardcoded to 30 s (ignores `-t`); test engine 10 s.
- `receive` with `-t 0` exits 0 even if no call ever connected.

**Audio / DSP**

- Sample-rate divergence: `analyze`=8 kHz, test engine=16 kHz; file rate ignored for timing (§6.4).
- Nyquist bin off-by-one in peak search; no sub-bin interpolation (`analyzer.c:123`).
- `magnitude_db` is relative, not dBFS; true-RMS/silence path is dead code.
- `peak_level_db` == average, not peak (`beep_detector.c:103`).
- `gap_duration_sec` unimplemented; trailing beep never flushed; `first_beep_time_sec==0` sentinel bug.
- WAV reader: 16-bit + mono + LE only; `audio_format` unchecked; no RIFF pad handling.

**Thread-safety** — PJSUA callbacks (worker thread) write `call.state`, `dtmf_buffer`,
`account.state` while the main thread busy-polls them, with **no locks/atomics/`volatile`**
(`call.c`, `account.c` vs `sip_ua.c`). `proxy_uri` is a shared `static char[512]`.

**Test framework** — `expect.beep_frequency`, top-level `timeout`, `receiver.timeout`,
`send_dtmf`/`expect_dtmf` `timeout`, and the entire `expect_beeps` action are parsed but
never enforced. `condition_eval`/`event_system`/`action_executor` are stubs. Test engine
emits no JSON.

**Docs vs code**

- README documents `--detect-beeps` (doesn't exist; real flag `-b/--beeps`).
- README's IVR example implies multiple `-d`/per-digit delays; parser overwrites → only the last `-d` is sent.
- README/`AUTOMATED_TESTING.md` omit: `interactive`, `--sip-port`, `--codecs`, `-j`, `-q`,
  `-l`, `-P`, `register -u`, `test -o/-s`, `analyze -b/-D/-s`, aliases, the whole TLS/proxy/
  auth-ID/SIPS/SRTP config surface.
- `AUTOMATED_TESTING.md` references config keys `rtp_port_start`/`rtp_port_count` that the parser never reads.
- Beep-detection defaults differ across `config.h` comments, `config.c`, README, and examples.
- `AUTOMATED_TESTING.md` coverage table lists only 01–12, omitting 13–16 and `beep_test.json`.

**Dead code** — `vu_config_save`/`add`/`remove`/`find_const`; `config.audio.*`,
`recordings_dir`, `tests_dir`, `json_output` config keys; `test -o/-s`, `interactive -a`,
`call auto_answer` field; the `test_*`/`step_*`/`beep_detected`/`audio_*` JSON constructors;
`audio_port.c`, `player.c`, `recorder.c`.
