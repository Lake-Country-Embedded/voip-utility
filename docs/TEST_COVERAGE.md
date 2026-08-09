# Test coverage matrix

What `voip-utility` can do, and where each capability is tested with a **positive**
(it works) and **negative** (it fails/rejects correctly) case.

## Test surfaces

| Tag | Suite | Needs | How to run |
|-----|-------|-------|------------|
| **C-unit** | `tests/unit/*.c` (Unity) | nothing | `meson test -C build` |
| **C-cli** | `tests/unit/test_analyze_cli.c` | built binary | `meson test -C build` |
| **C-scn** | `tests/*.json` (`run_test_suite.sh`) | live PBX | `./tests/run_test_suite.sh` |
| **C-int** | `tests/integration/run_integration.sh` + `steps/*.json` | live PBX + `busctl` | `./tests/integration/run_integration.sh` |
| **py-unit** | `python/tests/test_*.py` (mocked) | nothing | `pytest python/tests -m "not e2e"` |
| **py-e2e** | `python/voip_utility/selftest.py` + `test_selftest_e2e.py` | built binary + `busctl` | `voip-utility-selftest` / `pytest -m e2e` |
| **py-pbx** | `integration/sip_tests/test_voip_pkg.py` | live PBX | monorepo pytest |

The **py-e2e** self-test drives two local instances against each other on
127.0.0.1 (no PBX) and is the fastest way to see the whole stack — every check
below tagged py-e2e is a line in `voip-utility-selftest` output.

## Feature coverage

| Capability | Positive | Negative |
|------------|----------|----------|
| **SIP registration** | C-int `scn_register` (valid + TLS acct), C-scn 01, py-pbx `pbx` fixture | py-e2e *registration to unreachable server fails*; C-int `scn_register` (wrong password); `17_tls_negative_tests.sh` (UDP on TLS tier rejected) |
| **Outbound call connect** | py-e2e *outbound call connects*; C-int `scn_connect`; C-scn 01/13; py-pbx | py-e2e *call to dead peer fails cleanly*; C-int `scn_connect` (unknown ext 9999); C-unit `condition_eval` make_call-rejected |
| **Inbound call answer** | py-e2e *inbound call is answered*; py-pbx | py-e2e *receive times out with no caller* |
| **DTMF send + receive** | py-e2e *DTMF digits are received*; C-scn 02/03/11; C-int `scn_dtmf`; C-unit `condition_eval` expect_dtmf-match; py-unit daemon `wait_dtmf`; py-pbx scenario | py-e2e *no DTMF reported when none sent*; C-int `scn_dtmf` (no spurious); C-int `stepvocab_dtmf_neg`; C-unit `condition_eval` expect_dtmf-timeout |
| **Audio play + record** | py-e2e *play/record/analyze detects beeps*; C-scn 04-10/13-15 | py-e2e *silent media yields no beeps* |
| **Audio analysis (`analyze`)** | py-e2e *analyze counts bundled beeps*; C-cli beeps/stats/rate; C-unit `analyzer_file`; py-unit analysis-JSON parse | py-e2e *analyze reports 0 for silence* + *rejects a missing file*; C-cli silence=0 / missing-file / stereo exit 1; C-unit `analyzer` silence-invalid |
| **Live beep detection (in-call)** | C-scn 04 / `steps_beep_flow`; C-int `scn_beep` (3 beeps over D-Bus); C-unit `media_tap`, `condition_eval` expect_beep | C-scn 12 (silence→0); C-int `scn_beep` (silence); C-unit `media_tap` silence, `condition_eval` off-target / cadence-fail |
| **Codec negotiation (P2P)** | py-e2e *common codec negotiates*; C-int `scn_codec` (PCMU/PCMA/GSM/G722/opus + pick-from-list) | py-e2e *disjoint codecs negotiate no media*; C-int `scn_codec` (incompatible → no media) |
| **Config: inline (`--config-json`)** | py-e2e *valid inline config loads*; py-unit build_argv-inline; C-unit `load_from_string` | py-e2e *malformed inline config rejected*; C-unit `load_from_string` bad-JSON / NULL-args |
| **Config: file / stdin** | py-unit build_argv-file / build_argv-stdin | C-unit bad-JSON (shared parser) |
| **TLS transport** | C-scn 14/15/16; C-int `scn_register` TLS; C-unit transport-parse | `17_tls_negative_tests.sh`; C-unit transport fallback |
| **SRTP** | C-scn 15/16 (strict tier); C-unit srtp-parse; py-unit from_env srtp=mandatory | C-unit srtp bogus/NULL→disabled *(runtime SRTP-mandatory-vs-plain negotiation: gap, see below)* |
| **D-Bus daemon methods** | py-e2e *daemon call + live signals*; C-int `scn_daemon_makecall`; py-unit `list_calls` | py-e2e *daemon call to dead peer never connects*; C-int MakeCall unknown-acct→-1; py-unit make_call-raises-on-neg |
| **D-Bus daemon signals** | py-e2e (CallState + CallEnded); C-int `scn_beep`/`scn_dtmf` (BeepDetected/DtmfReceived); py-unit signal-parse/wait_* | py-unit `wait_state` timeout, signal filters (non-signal/other-iface/garbage), off-target beep |
| **Step engine** (make_call, expect_state, expect_audio, send/expect_dtmf, expect_beep, expect_hangup) | C-unit `condition_eval` (per step positive); C-int `stepvocab_*_pos`; C-scn `steps_beep_flow`; py-unit `scenario` builder; py-pbx scenario | C-unit `condition_eval` (per step negative: too-early/timeout/off-target/cadence/rejected); C-int `stepvocab_*_neg` |
| **`call_result` / `registration_result` summary (`-j`)** | py-unit summary picks call_result + registration_result; py-e2e reads `summary.codec/connected/dtmf_received/error` | py-unit summary-none-without-events |
| **`analysis` JSON output (`-j`)** | py-unit analysis-from-json; py-e2e (drives `analyze -j`) | (analyzer emits valid JSON only) |

## Known gaps (documented, low priority)

These need a live PBX or specific server config and are not in the no-PBX matrix:

- **Runtime SRTP negotiation failure** (mandatory vs plaintext peer) — only string
  parsing and positive TLS-tier calls are tested. Needs an Asterisk tier setup.
- **Explicit `answer` step** and **`record_audio` in the step engine** — answering
  is exercised via `auto_answer`, and `record_audio` via the legacy `actions`
  scenarios, but not as standalone step-engine steps.
- **Play/record failure negatives** (missing play file, unwritable record path).
- **Ring/no-answer timeout and busy (486) call rejection** at scenario level — only
  "unknown extension" rejection is covered.
