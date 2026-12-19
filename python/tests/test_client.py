import json

import pytest

from voip_utility import SipAccount, VoipClient, VoipConfig
from voip_utility.client import _analysis_from_json, _parse_analysis, _parse_jsonl


@pytest.fixture
def fake_binary(tmp_path):
    b = tmp_path / "voip-utility"
    b.write_text("#!/bin/sh\n")
    b.chmod(0o755)
    return b


@pytest.fixture
def config():
    return VoipConfig(accounts=[
        SipAccount(id="alice", username="1001", server="pbx", password="secret"),
    ])


def test_build_argv_inline(config, fake_binary):
    client = VoipClient(config, binary_path=fake_binary, config_mode="inline")
    argv, stdin = client.build_argv(["call", "-a", "alice", "-u", "sip:2@pbx"])
    assert stdin is None
    assert "--config-json" in argv
    payload = argv[argv.index("--config-json") + 1]
    assert json.loads(payload)["accounts"][0]["id"] == "alice"
    assert argv[-5:] == ["call", "-a", "alice", "-u", "sip:2@pbx"]


def test_build_argv_stdin(config, fake_binary):
    client = VoipClient(config, binary_path=fake_binary, config_mode="stdin")
    argv, stdin = client.build_argv(["register", "-a", "alice"])
    assert "-c" in argv and argv[argv.index("-c") + 1] == "-"
    assert json.loads(stdin)["accounts"][0]["id"] == "alice"


def test_build_argv_file_writes_temp(config, fake_binary):
    client = VoipClient(config, binary_path=fake_binary, config_mode="file")
    argv, stdin = client.build_argv(["register"])
    assert stdin is None
    cfg_path = argv[argv.index("-c") + 1]
    assert json.loads(open(cfg_path).read())["accounts"][0]["id"] == "alice"
    client.cleanup()


def test_global_flags_included(config, fake_binary):
    client = VoipClient(config, binary_path=fake_binary,
                        sip_port=5080, codecs="PCMU/8000/1", log_level="debug")
    argv, _ = client.build_argv(["register"], json_output=True)
    assert "--sip-port" in argv and "5080" in argv
    assert "--codecs" in argv and "PCMU/8000/1" in argv
    assert "-l" in argv and "debug" in argv
    assert "-j" in argv


def test_call_dispatch(config, fake_binary, monkeypatch):
    captured = {}

    def fake_run(command, subcommand_args, timeout, json_output=False):
        captured["command"] = command
        captured["args"] = list(subcommand_args)
        from voip_utility.results import CommandResult
        return CommandResult(command=command, ok=True, returncode=0)

    client = VoipClient(config, binary_path=fake_binary)
    monkeypatch.setattr(client, "_run", fake_run)
    result = client.call("alice", "sip:2@pbx", dtmf="123", dtmf_delay_ms=500,
                         record="out.wav", hangup_after=10)
    assert result.ok
    assert captured["command"] == "call"
    args = captured["args"]
    assert args[:5] == ["call", "-a", "alice", "-u", "sip:2@pbx"]
    assert "-d" in args and "123" in args
    assert "-D" in args and "500" in args
    assert "-r" in args
    assert "-H" in args and "10" in args


def test_receive_reject_replaces_auto_answer(config, fake_binary, monkeypatch):
    captured = {}

    def fake_run(command, subcommand_args, timeout, json_output=False):
        captured["args"] = list(subcommand_args)
        from voip_utility.results import CommandResult
        return CommandResult(command=command, ok=True, returncode=0)

    client = VoipClient(config, binary_path=fake_binary)
    monkeypatch.setattr(client, "_run", fake_run)
    client.receive("alice", reject=486, timeout=5)
    args = captured["args"]
    assert "--reject" in args and args[args.index("--reject") + 1] == "486"
    assert "--auto-answer" not in args


def test_command_result_summary_picks_call_result():
    from voip_utility.results import CommandResult
    events = [
        {"type": "calling", "uri": "sip:2@pbx"},
        {"type": "call_connected", "call_id": 0},
        {"type": "call_result", "success": True, "connected": True,
         "codec": "PCMU/8000", "duration_sec": 2.1},
    ]
    r = CommandResult(command="call", ok=True, returncode=0, events=events)
    assert r.summary["type"] == "call_result"
    assert r.summary["codec"] == "PCMU/8000"


def test_command_result_summary_none_without_events():
    from voip_utility.results import CommandResult
    r = CommandResult(command="call", ok=True, returncode=0, events=[])
    assert r.summary is None


def test_command_result_summary_picks_registration_result():
    from voip_utility.results import CommandResult
    events = [
        {"type": "registration_result", "account": "alice",
         "success": True, "registered": True, "state": "registered"},
    ]
    r = CommandResult(command="register", ok=True, returncode=0, events=events)
    assert r.summary["type"] == "registration_result"
    assert r.summary["registered"] is True


def test_analyze_missing_file_raises(config, fake_binary):
    client = VoipClient(config, binary_path=fake_binary)
    with pytest.raises(FileNotFoundError):
        client.analyze("/nope/missing.wav")


def test_parse_jsonl_ignores_noise():
    text = "\n".join([
        "starting up",
        '{"type":"calling","uri":"sip:2@pbx"}',
        "not json {",
        '{"type":"call_connected","call_id":0}',
    ])
    events = _parse_jsonl(text)
    assert [e["type"] for e in events] == ["calling", "call_connected"]


def test_parse_analysis_beep_report():
    # Real analyze -b output format (logged, per-beep lines + summary).
    out = (
        "INFO  Analyzing audio file: three_beeps.wav\n"
        "INFO  Analyzed 52 frames (8000 Hz, fft=512)\n"
        "INFO    Beep #1: 0.000s - 0.256s (256ms) @ 1000Hz, -24.8dB\n"
        "INFO    Beep #2: 0.480s - 0.768s (288ms) @ 1000Hz, -25.4dB\n"
        "INFO    Beep #3: 0.992s - 1.280s (288ms) @ 1000Hz, -25.4dB\n"
        "INFO  Detected beeps: 3\n"
    )
    a = _parse_analysis("three_beeps.wav", out)
    assert a.beep_count == 3
    assert a.frequencies == [1000.0, 1000.0, 1000.0]  # not the 8000 Hz rate


def test_analysis_from_json_event():
    event = {
        "type": "analysis", "file": "three_beeps.wav",
        "sample_rate": 8000, "beep_count": 3,
        "stats": {"peak_db": -24.1, "avg_frequency_hz": 1000.0},
        "beeps": [
            {"index": 1, "frequency_hz": 1000.0, "duration_ms": 256, "level_db": -24.8},
            {"index": 2, "frequency_hz": 1000.0, "duration_ms": 288, "level_db": -25.4},
            {"index": 3, "frequency_hz": 1000.0, "duration_ms": 288, "level_db": -25.4},
        ],
    }
    a = _analysis_from_json("three_beeps.wav", event)
    assert a.beep_count == 3
    assert a.frequencies == [1000.0, 1000.0, 1000.0]
    assert len(a.beeps) == 3
    assert a.beeps[0]["duration_ms"] == 256
    assert a.peak_db == -24.1
    assert a.avg_freq_hz == 1000.0


def test_parse_analysis_stats_report():
    out = (
        "INFO    Total frames: 61\n"
        "INFO    Peak level: -24.1 dB\n"
        "INFO    Average frequency: 1000.0 Hz\n"
        "INFO    Average level: -24.1 dB\n"
    )
    a = _parse_analysis("long_tone.wav", out)
    assert a.peak_db == -24.1
    assert a.avg_freq_hz == 1000.0


def test_signaling_flags(config, fake_binary):
    client = VoipClient(config, binary_path=fake_binary, dtmf_method="info",
                        dtmf_duration_ms=250, dtmf_info_type="dtmf",
                        detect_inband_dtmf=True, follow_redirects=True)
    argv, _ = client.build_argv(["call", "-a", "alice", "-u", "sip:2@pbx"])
    head = argv[:argv.index("call")]
    for flag in ("--detect-inband-dtmf", "--follow-redirects"):
        assert flag in head
    assert head[head.index("--dtmf-method") + 1] == "info"
    assert head[head.index("--dtmf-duration") + 1] == "250"
    assert head[head.index("--dtmf-info-type") + 1] == "dtmf"


def test_signaling_rejects_unknown_method(config, fake_binary):
    with pytest.raises(ValueError):
        VoipClient(config, binary_path=fake_binary, dtmf_method="rfc2833x")


def test_command_result_dtmf_events():
    from voip_utility.results import CommandResult
    events = [{"digit": "1", "method": "inband", "duration_ms": 120}]
    r = CommandResult(command="call", ok=True, returncode=0,
                      events=[{"type": "call_result", "dtmf_events": events}])
    assert r.dtmf_events == events
    assert CommandResult(command="call", ok=True, returncode=0).dtmf_events == []
