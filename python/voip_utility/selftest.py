"""Self-test: drive the built voip-utility binary against itself, no PBX.

Two local peer-to-peer instances call each other on 127.0.0.1, exercising the
whole stack end to end -- inline config, SIP signalling, RTP media, the
analyzer, and the D-Bus daemon with live event signals. Every feature that can
be exercised without a registrar is checked with BOTH a positive and a negative
case. Nothing external is required beyond the built binary and, for the daemon
checks, ``busctl``.

Run it as a command to validate a fresh build or environment::

    voip-utility-selftest            # or: python -m voip_utility.selftest

Features that need a live PBX (registration-positive, TLS/SRTP tiers, and the
step engine routing caller->callee) are covered by the monorepo integration
suite and the C ``tests/integration`` harness instead.
"""

from __future__ import annotations

import argparse
import socket
import sys
import threading
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Callable, List, Optional

from .client import VoipClient, find_binary
from .config import SipAccount, VoipConfig
from .daemon import DaemonError, VoipDaemon


@dataclass
class CheckResult:
    name: str
    feature: str
    polarity: str          # "positive" | "negative"
    ok: bool
    detail: str = ""
    skipped: bool = False


def _p2p_config() -> VoipConfig:
    return VoipConfig(accounts=[
        SipAccount(id="pa", username="pa", server="127.0.0.1", register=False),
        SipAccount(id="pb", username="pb", server="127.0.0.1", register=False),
    ])


def free_udp_port() -> int:
    """Return a currently-free UDP port (best effort; small TOCTOU window)."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]
    finally:
        s.close()


def _audio_dir(binary: Path) -> Optional[Path]:
    for base in (binary.parent.parent, binary.parent, Path.cwd()):
        candidate = base / "test_audio"
        if candidate.is_dir():
            return candidate
    return None


def _busctl_available() -> bool:
    import shutil
    return shutil.which("busctl") is not None


@dataclass
class _P2PResult:
    caller: object          # CommandResult
    receiver: object        # CommandResult


def _p2p_call(binary: Path, *, caller_codecs=None, receiver_codecs=None,
              dtmf=None, play=None, record=None, caller_uri_port=None,
              hangup_after=3) -> _P2PResult:
    """Run a peer-to-peer call and return both legs' results.

    ``caller_uri_port`` overrides the port the caller dials (use a dead port to
    force a failure). Otherwise the caller dials the receiver's port.
    """
    cfg = _p2p_config()
    rx_port, tx_port = free_udp_port(), free_udp_port()
    rx = VoipClient(cfg, binary_path=binary, sip_port=rx_port, codecs=receiver_codecs)
    tx = VoipClient(cfg, binary_path=binary, sip_port=tx_port, codecs=caller_codecs)

    receiver = rx.receive("pb", auto_answer=True, play=play, hangup_after=hangup_after + 2,
                          background=True, timeout=20)
    time.sleep(1.0)
    dial_port = caller_uri_port if caller_uri_port is not None else rx_port
    call = tx.call("pa", f"sip:pb@127.0.0.1:{dial_port}", dtmf=dtmf, record=record,
                   hangup_after=hangup_after, timeout=15)
    rx_result = receiver.stop()
    return _P2PResult(caller=call, receiver=rx_result)


# -- checks (feature, polarity) ------------------------------------------------

def check_call_connect(binary: Path) -> CheckResult:
    r = _p2p_call(binary, caller_codecs="PCMU/8000/1", receiver_codecs="PCMU/8000/1",
                  hangup_after=2)
    s = r.caller.summary or {}
    ok = bool(r.caller.ok and s.get("connected") and str(s.get("codec", "")).startswith("PCMU"))
    return CheckResult("outbound call connects", "outbound call", "positive", ok,
                       f"connected={s.get('connected')} codec={s.get('codec')}")


def check_call_dead_peer(binary: Path) -> CheckResult:
    r = _p2p_call(binary, caller_uri_port=free_udp_port(), hangup_after=2)
    s = r.caller.summary or {}
    ok = (not r.caller.ok) and (s.get("connected") is False) and bool(s.get("error"))
    return CheckResult("call to dead peer fails cleanly", "outbound call", "negative", ok,
                       f"success={s.get('success')} error={s.get('error')}")


def check_receive_answer(binary: Path) -> CheckResult:
    r = _p2p_call(binary, caller_codecs="PCMU/8000/1", receiver_codecs="PCMU/8000/1",
                  hangup_after=2)
    s = r.receiver.summary or {}
    ok = bool(r.receiver.ok and s.get("connected"))
    return CheckResult("inbound call is answered", "inbound receive", "positive", ok,
                       f"receiver connected={s.get('connected')}")


def check_receive_timeout(binary: Path) -> CheckResult:
    cfg = _p2p_config()
    rx = VoipClient(cfg, binary_path=binary, sip_port=free_udp_port())
    result = rx.receive("pb", auto_answer=True, timeout=2)   # nobody calls
    s = result.summary or {}
    ok = (not result.ok) and bool(s.get("error"))
    return CheckResult("receive times out with no caller", "inbound receive", "negative", ok,
                       f"success={s.get('success')} error={s.get('error')}")


def check_receive_reject(binary: Path) -> CheckResult:
    cfg = _p2p_config()
    rx_port = free_udp_port()
    rx = VoipClient(cfg, binary_path=binary, sip_port=rx_port)
    tx = VoipClient(cfg, binary_path=binary, sip_port=free_udp_port())
    receiver = rx.receive("pb", reject=486, background=True, timeout=15)
    time.sleep(1.0)
    call = tx.call("pa", f"sip:pb@127.0.0.1:{rx_port}", hangup_after=2, timeout=8)
    rx_result = receiver.stop()
    cs, rs = call.summary or {}, rx_result.summary or {}
    ok = (not call.ok and cs.get("hangup_code") == 486
          and rx_result.ok and rs.get("rejected_code") == 486)
    return CheckResult("receive --reject sends the status", "inbound receive", "negative",
                       ok, f"caller code={cs.get('hangup_code')} "
                           f"receiver rejected={rs.get('rejected_code')}")


def check_dtmf_received(binary: Path) -> CheckResult:
    r = _p2p_call(binary, caller_codecs="PCMU/8000/1", receiver_codecs="PCMU/8000/1",
                  dtmf="789", hangup_after=3)
    s = r.receiver.summary or {}
    ok = s.get("dtmf_received") == "789"
    return CheckResult("DTMF digits are received", "DTMF", "positive", ok,
                       f"dtmf_received={s.get('dtmf_received')!r}")


def check_dtmf_absent(binary: Path) -> CheckResult:
    r = _p2p_call(binary, caller_codecs="PCMU/8000/1", receiver_codecs="PCMU/8000/1",
                  hangup_after=2)   # no DTMF sent
    s = r.receiver.summary or {}
    ok = not s.get("dtmf_received")   # absent/empty
    return CheckResult("no DTMF reported when none sent", "DTMF", "negative", ok,
                       f"dtmf_received={s.get('dtmf_received')!r}")


def check_media_beeps(binary: Path) -> CheckResult:
    audio = _audio_dir(binary)
    if not audio or not (audio / "three_beeps.wav").exists():
        return CheckResult("play/record/analyze detects beeps", "media", "positive",
                           False, "test_audio/three_beeps.wav missing", skipped=True)
    import tempfile
    rec = Path(tempfile.mkdtemp()) / "rx.wav"
    r = _p2p_call(binary, caller_codecs="PCMU/8000/1", receiver_codecs="PCMU/8000/1",
                  play=str(audio / "three_beeps.wav"), record=str(rec), hangup_after=4)
    if not r.caller.ok or not rec.exists():
        return CheckResult("play/record/analyze detects beeps", "media", "positive",
                           False, "call/record failed")
    n = VoipClient(_p2p_config(), binary_path=binary).analyze(rec, beeps=True).beep_count
    return CheckResult("play/record/analyze detects beeps", "media", "positive",
                       bool(n and n >= 1), f"{n} beeps in recording")


def check_media_silence(binary: Path) -> CheckResult:
    audio = _audio_dir(binary)
    if not audio or not (audio / "silence.wav").exists():
        return CheckResult("silent media yields no beeps", "media", "negative",
                           False, "test_audio/silence.wav missing", skipped=True)
    import tempfile
    rec = Path(tempfile.mkdtemp()) / "rx.wav"
    r = _p2p_call(binary, caller_codecs="PCMU/8000/1", receiver_codecs="PCMU/8000/1",
                  play=str(audio / "silence.wav"), record=str(rec), hangup_after=4)
    if not r.caller.ok or not rec.exists():
        return CheckResult("silent media yields no beeps", "media", "negative",
                           False, "call/record failed")
    n = VoipClient(_p2p_config(), binary_path=binary).analyze(rec, beeps=True).beep_count
    return CheckResult("silent media yields no beeps", "media", "negative",
                       n == 0, f"{n} beeps in recording")


def check_analyze_beeps(binary: Path) -> CheckResult:
    audio = _audio_dir(binary)
    if not audio:
        return CheckResult("analyze counts bundled beeps", "analyze", "positive",
                           False, "test_audio missing", skipped=True)
    client = VoipClient(_p2p_config(), binary_path=binary)
    for name, expected in {"three_beeps.wav": 3, "beep_1000hz.wav": 1}.items():
        wav = audio / name
        if not wav.exists():
            continue
        got = client.analyze(wav, beeps=True).beep_count
        if got != expected:
            return CheckResult("analyze counts bundled beeps", "analyze", "positive",
                               False, f"{name}: expected {expected}, got {got}")
    return CheckResult("analyze counts bundled beeps", "analyze", "positive", True,
                       "three_beeps=3, beep_1000hz=1")


def check_analyze_silence(binary: Path) -> CheckResult:
    audio = _audio_dir(binary)
    if not audio or not (audio / "silence.wav").exists():
        return CheckResult("analyze reports 0 beeps for silence", "analyze", "negative",
                           False, "silence.wav missing", skipped=True)
    got = VoipClient(_p2p_config(), binary_path=binary).analyze(audio / "silence.wav",
                                                                beeps=True).beep_count
    return CheckResult("analyze reports 0 beeps for silence", "analyze", "negative",
                       got == 0, f"beep_count={got}")


def check_analyze_missing(binary: Path) -> CheckResult:
    client = VoipClient(_p2p_config(), binary_path=binary)
    try:
        client.analyze("/nonexistent/nope.wav", beeps=True)
        return CheckResult("analyze rejects a missing file", "analyze", "negative",
                           False, "no error raised")
    except FileNotFoundError:
        return CheckResult("analyze rejects a missing file", "analyze", "negative",
                           True, "FileNotFoundError raised")


def check_codec_match(binary: Path) -> CheckResult:
    r = _p2p_call(binary, caller_codecs="PCMU/8000/1", receiver_codecs="PCMU/8000/1",
                  hangup_after=2)
    s = r.caller.summary or {}
    ok = str(s.get("codec", "")).startswith("PCMU")
    return CheckResult("common codec negotiates", "codec", "positive", ok,
                       f"codec={s.get('codec')}")


def check_codec_mismatch(binary: Path) -> CheckResult:
    # Caller offers only PCMU, receiver only PCMA: SIP connects but no media codec.
    r = _p2p_call(binary, caller_codecs="PCMU/8000/1", receiver_codecs="PCMA/8000/1",
                  hangup_after=2)
    s = r.caller.summary or {}
    ok = "codec" not in s   # no common codec negotiated
    return CheckResult("disjoint codecs negotiate no media", "codec", "negative", ok,
                       f"codec={s.get('codec')!r}")


def check_daemon_call(binary: Path) -> CheckResult:
    if not _busctl_available():
        return CheckResult("daemon call + live signals", "daemon", "positive",
                           False, "busctl not installed", skipped=True)
    cfg = _p2p_config()
    rx_port, d_port = free_udp_port(), free_udp_port()
    rx = VoipClient(cfg, binary_path=binary, sip_port=rx_port)
    recv = rx.receive("pb", auto_answer=True, hangup_after=5, background=True, timeout=20)
    time.sleep(1.0)
    try:
        with VoipDaemon(cfg, binary_path=binary, sip_port=d_port) as d:
            cid = d.make_call("pa", f"sip:pb@127.0.0.1:{rx_port}")
            if not d.wait_state(cid, "connected", timeout=8):
                return CheckResult("daemon call + live signals", "daemon", "positive",
                                   False, "no connected signal")
            if not d.wait_hangup(cid, timeout=10):
                return CheckResult("daemon call + live signals", "daemon", "positive",
                                   False, "no hangup signal")
    except Exception as exc:  # noqa: BLE001
        return CheckResult("daemon call + live signals", "daemon", "positive",
                           False, f"{type(exc).__name__}: {exc}")
    finally:
        recv.stop()
    return CheckResult("daemon call + live signals", "daemon", "positive", True,
                       "connected + hangup signals")


def check_daemon_sip_port(binary: Path) -> CheckResult:
    name = "daemon listens on --sip-port"
    if not _busctl_available():
        return CheckResult(name, "daemon", "positive", False, "busctl not installed",
                           skipped=True)
    cfg = _p2p_config()
    d_port = free_udp_port()
    tx = VoipClient(cfg, binary_path=binary, sip_port=free_udp_port())
    try:
        with VoipDaemon(cfg, binary_path=binary, sip_port=d_port) as d:
            bound = d.get_sip_port()
            if bound != d_port:
                return CheckResult(name, "daemon", "positive", False,
                                   f"bound port {bound}, requested {d_port}")
            caller = threading.Thread(
                target=tx.call, args=("pa", f"sip:pb@127.0.0.1:{d_port}"),
                kwargs={"hangup_after": 2, "timeout": 8}, daemon=True)
            caller.start()
            cid = d.wait_incoming(timeout=8)
            if cid is not None:
                d.answer(cid, 486)
            caller.join(timeout=15)
    except Exception as exc:  # noqa: BLE001
        return CheckResult(name, "daemon", "positive", False,
                           f"{type(exc).__name__}: {exc}")
    return CheckResult(name, "daemon", "positive", cid is not None,
                       f"bound={bound} incoming={cid}")


def check_daemon_dead_peer(binary: Path) -> CheckResult:
    if not _busctl_available():
        return CheckResult("daemon call to dead peer never connects", "daemon", "negative",
                           False, "busctl not installed", skipped=True)
    cfg = _p2p_config()
    try:
        with VoipDaemon(cfg, binary_path=binary, sip_port=free_udp_port()) as d:
            try:
                # MakeCall is async: it returns an id immediately (or -1 if the
                # call can't even be created). Either way it must NOT connect.
                cid = d.make_call("pa", f"sip:pb@127.0.0.1:{free_udp_port()}")
            except DaemonError:
                return CheckResult("daemon call to dead peer never connects", "daemon",
                                   "negative", True, "make_call rejected (-1)")
            connected = d.wait_state(cid, "connected", timeout=4)
            return CheckResult("daemon call to dead peer never connects", "daemon",
                               "negative", not connected,
                               f"connected={connected} (expected False)")
    except Exception as exc:  # noqa: BLE001
        return CheckResult("daemon call to dead peer never connects", "daemon", "negative",
                           False, f"daemon startup failed: {exc}")


def check_register_unreachable(binary: Path) -> CheckResult:
    cfg = VoipConfig(accounts=[
        SipAccount(id="x", username="x", password="p", server="127.0.0.1", port=9),
    ])
    result = VoipClient(cfg, binary_path=binary).register("x", timeout=3)
    s = result.summary or {}
    ok = (not result.ok) and (s.get("success") is False)
    return CheckResult("registration to unreachable server fails", "registration",
                       "negative", ok, f"success={s.get('success')} state={s.get('state')}")


def check_config_bad_json(binary: Path) -> CheckResult:
    # Drive the binary directly with malformed inline config.
    import subprocess
    proc = subprocess.run([str(binary), "--config-json", "{not valid", "register", "-a", "x"],
                          capture_output=True, text=True)
    ok = proc.returncode != 0
    return CheckResult("malformed inline config is rejected", "config", "negative", ok,
                       f"exit={proc.returncode}")


def check_config_inline(binary: Path) -> CheckResult:
    # A valid inline config reaches a subcommand (register attempt, not a config error).
    cfg = _p2p_config()
    result = VoipClient(cfg, binary_path=binary).register("pa", timeout=2)
    # The registration itself may fail (no registrar); the point is the inline
    # config loaded without a config error.
    ok = "failed to load inline config" not in result.stderr.lower()
    return CheckResult("valid inline config loads", "config", "positive", ok,
                       "inline --config-json accepted")


CHECKS: List[Callable[[Path], CheckResult]] = [
    check_call_connect, check_call_dead_peer,
    check_receive_answer, check_receive_timeout, check_receive_reject,
    check_dtmf_received, check_dtmf_absent,
    check_media_beeps, check_media_silence,
    check_analyze_beeps, check_analyze_silence, check_analyze_missing,
    check_codec_match, check_codec_mismatch,
    check_daemon_call, check_daemon_sip_port, check_daemon_dead_peer,
    check_register_unreachable,
    check_config_inline, check_config_bad_json,
]


def run_all(binary: Optional[Path] = None) -> List[CheckResult]:
    b = Path(binary) if binary else find_binary()
    return [check(b) for check in CHECKS]


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(
        prog="voip-utility-selftest",
        description="Peer-to-peer self-test of the voip-utility stack (no PBX).",
    )
    parser.add_argument("--binary", help="path to the voip-utility binary")
    args = parser.parse_args(argv)

    try:
        binary = Path(args.binary) if args.binary else find_binary()
    except FileNotFoundError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2

    print(f"voip-utility self-test (binary: {binary})\n")
    results = run_all(binary)

    # Group by feature for a matrix-style report.
    feature_order: List[str] = []
    for r in results:
        if r.feature not in feature_order:
            feature_order.append(r.feature)

    failed = 0
    for feature in feature_order:
        print(f"  {feature}")
        for r in [x for x in results if x.feature == feature]:
            if r.skipped:
                status = "SKIP"
            elif r.ok:
                status = "PASS"
            else:
                status = "FAIL"
                failed += 1
            print(f"      [{status}] ({r.polarity[:3]}) {r.name:<40} {r.detail}")

    passed = sum(1 for r in results if r.ok and not r.skipped)
    skipped = sum(1 for r in results if r.skipped)
    print(f"\n{passed} passed, {failed} failed, {skipped} skipped "
          f"({len(feature_order)} features, positive + negative)")
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
