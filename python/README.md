# voip_utility (Python)

Python bindings and pytest fixtures for the `voip-utility` SIP testing tool.
Define SIP accounts in Python, drive every feature of the tool, and write
call-flow tests two ways — a deterministic step builder and a live event-driven
daemon client — without hand-building CLI argv or on-disk config files.

## Install

```bash
pip install -e testing/tools/voip-utility/python
```

Requires the built `voip-utility` binary (auto-discovered in the repo `build/`
dir, `/usr/local/bin`, or `$PATH`) and `busctl` (from systemd) for the daemon
client. Runtime is otherwise pure standard library.

## Config in Python (no hard-coded file)

```python
from voip_utility import VoipConfig, SipAccount

cfg = VoipConfig(accounts=[
    SipAccount(id="alice", username="1001", password="secret", server="pbx.local"),
    SipAccount(id="bob",   username="1002", password="secret", server="pbx.local"),
])
```

The config is passed to the tool **inline** (`--config-json`), so credentials
never touch disk. `VoipConfig.from_env_json(env, repo_root=...)` builds one
directly from the monorepo `environment.json` structure.

## Three ways to drive it

**One-shot commands** — typed, synchronous:

```python
from voip_utility import VoipClient

client = VoipClient(cfg)
result = client.call("alice", "sip:1002@pbx.local", dtmf="123#", hangup_after=5)
assert result.ok

# background answerer
rx = client.receive("bob", auto_answer=True, hangup_after=10, background=True)
...
rx.stop()
```

**Step builder** — a call flow expressed in Python, run through the tool's
step engine (`test -f`), with per-step pass/fail:

```python
from voip_utility import Scenario, Endpoint

result = (
    Scenario("IVR", caller=Endpoint("alice", "sip:8000@pbx.local"),
                     receiver=Endpoint("bob", auto_answer=True))
    .make_call(expect="accepted", timeout_ms=10000)
    .expect_audio(min_level_db=-35, min_duration_ms=1500, window_ms=8000)
    .send_dtmf("1")
    .expect_beep(count=3, frequency=1000, window_ms=10000)
    .expect_hangup(max_ms=30000)
    .run(client)
)
assert result.passed, result.failed_step
```

**Live daemon** — interactive, event-driven; await signals inline with
assertions:

```python
from voip_utility import VoipDaemon

with VoipDaemon(cfg) as d:
    cid = d.make_call("alice", "sip:1002@pbx.local")
    assert d.wait_state(cid, "connected", timeout=5)
    d.send_dtmf(cid, "123")
    beep = d.wait_beep(cid, frequency=1000, timeout=8)
    assert beep is not None
```

## pytest fixtures

Installing the package registers a pytest plugin. Override `voip_config` in your
`conftest.py` to supply accounts; then use `voip_client`, `voip_daemon`,
`voip_daemon_factory`, and `voip_scenario`:

```python
@pytest.fixture(scope="session")
def voip_config(environment_json):
    return VoipConfig.from_env_json(environment_json, repo_root=str(REPO_ROOT))

def test_dtmf(voip_client, voip_scenario):
    scenario = voip_scenario("dtmf", caller=("alice", "sip:1002@pbx.local"),
                             receiver="bob")
    scenario.send_dtmf("12345").expect_dtmf("12345", role="receiver").hangup()
    assert scenario.run(voip_client).passed
```

## Self-test (validate a build, no PBX)

The package can test the whole stack against the built binary by having two
local instances call each other on `127.0.0.1` — exercising inline config, SIP
signalling, RTP media, the analyzer, and the D-Bus daemon with live events. No
registrar or DUT required. Every feature is checked with a **positive** and a
**negative** case, so the command output doubles as a coverage report.

```bash
voip-utility-selftest              # or: python -m voip_utility.selftest
```

```
  outbound call
      [PASS] (pos) outbound call connects                   connected=True codec=PCMU/8000
      [PASS] (neg) call to dead peer fails cleanly          success=False error=call did not connect
  inbound receive
      [PASS] (pos) inbound call is answered                 receiver connected=True
      [PASS] (neg) receive times out with no caller         success=False error=timeout ...
  DTMF
      [PASS] (pos) DTMF digits are received                 dtmf_received='789'
      [PASS] (neg) no DTMF reported when none sent          dtmf_received=None
  media / analyze / codec / daemon / registration / config ...
  18 passed, 0 failed, 0 skipped (9 features, positive + negative)
```

See **[docs/TEST_COVERAGE.md](../docs/TEST_COVERAGE.md)** for the full matrix
across all test surfaces (C unit, PBX scenario, integration, Python unit/e2e).

## Tests

```bash
pip install -e testing/tools/voip-utility/python[dev]

# Fast unit tests (builders/parsers, mocked; no binary needed):
pytest testing/tools/voip-utility/python/tests -m "not e2e"

# End-to-end self-tests that drive the real binary peer-to-peer (no PBX;
# skip automatically if the binary/busctl are missing):
pytest testing/tools/voip-utility/python/tests -m e2e
```

Structured output: the client parses the tool's JSON (`-j`) events, never
human-readable logs — e.g. `analyze` consumes the `analysis` object, and step
runs consume `step_completed` events.
