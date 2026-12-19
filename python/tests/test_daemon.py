import json

from voip_utility import SipAccount, VoipConfig
from voip_utility.daemon import Signal, VoipDaemon, _parse_signal_line
from voip_utility.results import CallInfo


def _make_daemon(fake_binary):
    cfg = VoipConfig(accounts=[SipAccount(id="a", username="1", server="s", register=False)])
    return VoipDaemon(cfg, binary_path=fake_binary)


import pytest


@pytest.fixture
def fake_binary(tmp_path):
    b = tmp_path / "voip-utility"
    b.write_text("#!/bin/sh\n")
    b.chmod(0o755)
    return b


def test_parse_signal_line_beep():
    line = json.dumps({
        "type": "signal", "interface": "com.lce.VoipUtility.Manager",
        "member": "BeepDetected", "payload": {"type": "iddd", "data": [0, 1000.0, 0.2, -20.0]},
    })
    sig = _parse_signal_line(line)
    assert sig.member == "BeepDetected"
    assert sig.data == [0, 1000.0, 0.2, -20.0]


def test_parse_signal_line_filters_non_signal_and_other_iface():
    method = json.dumps({"type": "method_call", "interface": "com.lce.VoipUtility.Manager",
                         "member": "MakeCall", "payload": {"data": ["a", "sip:x"]}})
    other = json.dumps({"type": "signal", "interface": "org.freedesktop.DBus",
                        "member": "NameOwnerChanged", "payload": {"data": []}})
    assert _parse_signal_line(method) is None
    assert _parse_signal_line(other) is None
    assert _parse_signal_line("garbage") is None


def test_wait_state_matches(fake_binary):
    d = _make_daemon(fake_binary)
    d._events.put(Signal("CallStateChanged", [0, "calling"]))
    d._events.put(Signal("CallStateChanged", [0, "connected"]))
    assert d.wait_state(0, "connected", timeout=1.0) is True


def test_wait_state_timeout(fake_binary):
    d = _make_daemon(fake_binary)
    d._events.put(Signal("CallStateChanged", [1, "connected"]))  # wrong call id
    assert d.wait_state(0, "connected", timeout=0.2) is False


def test_wait_beep_frequency_tolerance(fake_binary):
    d = _make_daemon(fake_binary)
    d._events.put(Signal("BeepDetected", [0, 480.0, 0.2, -20.0]))   # off-target
    d._events.put(Signal("BeepDetected", [0, 1010.0, 0.2, -20.0]))  # within tolerance
    beep = d.wait_beep(0, frequency=1000.0, tolerance=150.0, timeout=1.0)
    assert beep is not None
    assert abs(beep.frequency - 1010.0) < 1e-6


def test_wait_dtmf_accumulates(fake_binary):
    d = _make_daemon(fake_binary)
    for digit in "123":
        d._events.put(Signal("DtmfReceived", [0, digit]))
    assert d.wait_dtmf(0, "123", timeout=1.0) is True


def test_list_calls_parses_nested_array(fake_binary, monkeypatch):
    d = _make_daemon(fake_binary)
    # busctl nests a(isss) as [[ [id,state,uri,acct], ... ]]
    monkeypatch.setattr(d, "_call", lambda *a, **k: [[[0, "connected", "sip:2@pbx", "alice"]]])
    calls = d.list_calls()
    assert calls == [CallInfo(call_id=0, state="connected", remote_uri="sip:2@pbx", account="alice")]


def test_make_call_raises_on_negative(fake_binary, monkeypatch):
    d = _make_daemon(fake_binary)
    monkeypatch.setattr(d, "_call", lambda *a, **k: [-1])
    with pytest.raises(Exception):
        d.make_call("alice", "sip:x@pbx")


def test_get_sip_port(fake_binary, monkeypatch):
    d = _make_daemon(fake_binary)
    seen = []
    monkeypatch.setattr(d, "_call", lambda *a, **k: seen.append(a) or [5099])
    assert d.get_sip_port() == 5099
    assert seen == [("GetSipPort",)]


def test_lists_name_matches_whole_column():
    from voip_utility.daemon import _lists_name
    out = ("NAME PID PROCESS\n"
           "com.lce.VoipUtility.t2 10 voip-utility\n")
    assert _lists_name(out, "com.lce.VoipUtility.t2")
    assert not _lists_name(out, "com.lce.VoipUtility")


def test_custom_bus_name_used_for_calls(fake_binary, monkeypatch):
    cfg = VoipConfig(accounts=[SipAccount(id="a", username="1", server="s", register=False)])
    d = VoipDaemon(cfg, binary_path=fake_binary, bus_name="com.lce.VoipUtility.x")
    seen = {}

    def fake_run(cmd, **kw):
        seen["cmd"] = cmd
        class P:
            returncode = 0
            stdout = '{"type":"b","data":[true]}'
            stderr = ""
        return P()

    monkeypatch.setattr("voip_utility.daemon.subprocess.run", fake_run)
    assert d.send_dtmf(0, "12", method="inband", duration_ms=80)
    cmd = seen["cmd"]
    assert "com.lce.VoipUtility.x" in cmd
    assert cmd[cmd.index("SendDtmfWith") + 1:] == ["issi", "0", "12", "inband", "80"]
