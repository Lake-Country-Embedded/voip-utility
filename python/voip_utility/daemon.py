"""Live, event-driven client of the voip-utility D-Bus daemon.

Starts ``voip-utility daemon`` with an inline config, drives calls through the
``com.lce.VoipUtility`` interface, and lets tests await live signals
(CallStateChanged, BeepDetected, DtmfReceived, ...) inline with assertions.

Uses ``busctl`` as the D-Bus transport (matching the repo's existing pattern in
phoned_tests) so there is no third-party Python D-Bus dependency. Methods go
through ``busctl call --json=short`` and signals are read from a background
``busctl monitor --json=short`` reader thread.

    with VoipDaemon(config) as d:
        cid = d.make_call("alice", "sip:1002@pbx")
        d.wait_state(cid, "connected", timeout=5)
        d.send_dtmf(cid, "123")
        beep = d.wait_beep(cid, frequency=1000, timeout=8)
        assert beep is not None
"""

from __future__ import annotations

import json
import queue
import subprocess
import threading
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Dict, List, Optional, Union

from .client import find_binary, signaling_args
from .config import VoipConfig
from .results import BeepEvent, CallInfo

BUS_NAME = "com.lce.VoipUtility"
OBJECT_PATH = "/com/lce/VoipUtility"
INTERFACE = "com.lce.VoipUtility.Manager"

PathLike = Union[str, Path]


@dataclass
class Signal:
    """A decoded D-Bus signal from the daemon."""

    member: str            # e.g. "CallStateChanged", "BeepDetected"
    data: List[Any]        # positional payload, in interface-signature order


class DaemonError(RuntimeError):
    pass


def _parse_signal_line(line: str) -> Optional[Signal]:
    """Decode one ``busctl --json=short monitor`` line into a Signal.

    Returns None for non-JSON lines, non-signal messages, and signals from
    other interfaces.
    """
    line = line.strip()
    if not line.startswith("{"):
        return None
    try:
        msg = json.loads(line)
    except ValueError:
        return None
    if msg.get("type") != "signal" or msg.get("interface") != INTERFACE:
        return None
    payload = msg.get("payload") or {}
    return Signal(member=msg.get("member", ""), data=list(payload.get("data", [])))


def _lists_name(busctl_list: str, name: str) -> bool:
    """Whether ``busctl list`` output has ``name`` as a whole first column."""
    return any(line.split(None, 1)[:1] == [name]
               for line in busctl_list.splitlines())


class VoipDaemon:
    """Manage a voip-utility daemon and talk to it over D-Bus via busctl."""

    def __init__(
        self,
        config: VoipConfig,
        bus: str = "session",
        binary_path: Optional[PathLike] = None,
        startup_timeout: float = 10.0,
        log_file: Optional[PathLike] = None,
        sip_port: Optional[int] = None,
        codecs: Optional[str] = None,
        bus_name: str = BUS_NAME,
        dtmf_method: Optional[str] = None,
        dtmf_duration_ms: Optional[int] = None,
        dtmf_info_type: Optional[str] = None,
        detect_inband_dtmf: bool = False,
        follow_redirects: bool = False,
    ):
        if bus not in ("session", "system"):
            raise ValueError(f"bus must be 'session' or 'system', got {bus!r}")
        self.config = config
        self.bus = bus
        self.binary_path = find_binary(binary_path)
        self.startup_timeout = startup_timeout
        self.log_file = Path(log_file) if log_file else None
        self.sip_port = sip_port
        self.codecs = codecs
        self.bus_name = bus_name
        self.signaling = signaling_args(
            dtmf_method, dtmf_duration_ms, None, dtmf_info_type,
            detect_inband_dtmf, follow_redirects)

        self._bus_flag = "--user" if bus == "session" else "--system"
        self._proc: Optional[subprocess.Popen] = None
        self._monitor: Optional[subprocess.Popen] = None
        self._reader: Optional[threading.Thread] = None
        self._events: "queue.Queue[Signal]" = queue.Queue()
        self._stop = threading.Event()

    # -- lifecycle ---------------------------------------------------------

    def start(self) -> "VoipDaemon":
        if self._proc is not None:
            raise DaemonError("daemon already started")

        # Fail fast if a daemon already owns the name: otherwise our process
        # can't acquire it and we'd end up driving someone else's daemon.
        if self._name_owned():
            raise DaemonError(
                f"{self.bus_name} is already owned on the {self.bus} bus; "
                f"another voip-utility daemon is running (pass bus_name= to "
                f"run several)"
            )

        log_fh = open(self.log_file, "w") if self.log_file else subprocess.DEVNULL
        argv = [str(self.binary_path), "--config-json", self.config.to_json()]
        if self.sip_port is not None:
            argv += ["--sip-port", str(self.sip_port)]
        if self.codecs:
            argv += ["--codecs", self.codecs]
        argv += self.signaling
        argv += ["daemon", "--session" if self.bus == "session" else "--system"]
        if self.bus_name != BUS_NAME:
            argv += ["--bus-name", self.bus_name]
        self._proc = subprocess.Popen(argv, stdout=log_fh, stderr=log_fh)

        self._wait_for_bus_name()
        self._start_monitor()
        return self

    def _wait_for_bus_name(self) -> None:
        deadline = time.monotonic() + self.startup_timeout
        while time.monotonic() < deadline:
            if self._proc is not None and self._proc.poll() is not None:
                raise DaemonError(
                    f"daemon exited during startup (code {self._proc.returncode}); "
                    f"see log {self.log_file or '(none)'}"
                )
            if self._name_owned():
                return
            time.sleep(0.1)
        raise DaemonError(
            f"daemon did not claim {self.bus_name} within {self.startup_timeout}s"
        )

    def _name_owned(self) -> bool:
        listed = subprocess.run(
            ["busctl", self._bus_flag, "list", "--no-pager"],
            capture_output=True, text=True,
        )
        return _lists_name(listed.stdout, self.bus_name)

    def _start_monitor(self) -> None:
        self._monitor = subprocess.Popen(
            ["busctl", self._bus_flag, "--json=short", "monitor", self.bus_name],
            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True,
        )
        self._reader = threading.Thread(target=self._read_signals, daemon=True)
        self._reader.start()

    def _read_signals(self) -> None:
        assert self._monitor is not None and self._monitor.stdout is not None
        for line in self._monitor.stdout:
            if self._stop.is_set():
                break
            sig = _parse_signal_line(line)
            if sig is not None:
                self._events.put(sig)

    def stop(self) -> None:
        self._stop.set()
        for proc in (self._monitor, self._proc):
            if proc is not None and proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.kill()
        self._monitor = None
        self._proc = None

    def __enter__(self) -> "VoipDaemon":
        return self.start()

    def __exit__(self, *exc: Any) -> None:
        self.stop()

    # -- raw busctl helpers ------------------------------------------------

    def _call(self, method: str, signature: str = "", *args: Any) -> List[Any]:
        cmd = ["busctl", self._bus_flag, "--json=short", "call",
               self.bus_name, OBJECT_PATH, INTERFACE, method]
        if signature:
            cmd.append(signature)
            cmd += [str(a) for a in args]
        proc = subprocess.run(cmd, capture_output=True, text=True)
        if proc.returncode != 0:
            raise DaemonError(f"{method} failed: {proc.stderr.strip()}")
        out = proc.stdout.strip()
        if not out:
            return []
        try:
            return json.loads(out).get("data", [])
        except ValueError:
            return []

    # -- methods -----------------------------------------------------------

    def register_account(self, account: str) -> bool:
        data = self._call("RegisterAccount", "s", account)
        return bool(data and data[0])

    def make_call(self, account: str, uri: str) -> int:
        data = self._call("MakeCall", "ss", account, uri)
        call_id = int(data[0]) if data else -1
        if call_id < 0:
            raise DaemonError(f"MakeCall({account}, {uri}) returned {call_id}")
        return call_id

    def answer(self, call_id: int, code: int = 200) -> bool:
        data = self._call("Answer", "ii", call_id, code)
        return bool(data and data[0])

    def hangup(self, call_id: int, code: int = 200) -> bool:
        data = self._call("Hangup", "ii", call_id, code)
        return bool(data and data[0])

    def send_dtmf(self, call_id: int, digits: str, method: Optional[str] = None,
                  duration_ms: Optional[int] = None) -> bool:
        """Send digits; ``method`` is rfc4733, inband or info (default: the
        daemon's ``--dtmf-method``), ``duration_ms`` the per-digit length."""
        if method is None and duration_ms is None:
            data = self._call("SendDtmf", "is", call_id, digits)
        else:
            data = self._call("SendDtmfWith", "issi", call_id, digits,
                              method or "", int(duration_ms or 0))
        return bool(data and data[0])

    def play_file(self, call_id: int, wav: PathLike) -> bool:
        data = self._call("PlayFile", "is", call_id, str(wav))
        return bool(data and data[0])

    def start_record(self, call_id: int, wav: PathLike) -> bool:
        data = self._call("StartRecord", "is", call_id, str(wav))
        return bool(data and data[0])

    def stop_record(self, call_id: int) -> bool:
        data = self._call("StopRecord", "i", call_id)
        return bool(data and data[0])

    def list_calls(self) -> List[CallInfo]:
        # ListCalls returns a(isss); busctl nests the array once.
        data = self._call("ListCalls")
        rows = data[0] if data else []
        return [CallInfo(call_id=int(r[0]), state=str(r[1]),
                         remote_uri=str(r[2]), account=str(r[3])) for r in rows]

    def get_call(self, call_id: int) -> Optional[CallInfo]:
        data = self._call("GetCall", "i", call_id)
        # signature bisssxxx: found, id, state, remote, account, start, connect, end
        if not data or not data[0]:
            return None
        return CallInfo(call_id=int(data[1]), state=str(data[2]),
                        remote_uri=str(data[3]), account=str(data[4]))

    def get_sip_port(self) -> int:
        """Local UDP port the daemon's SIP transport is bound to."""
        data = self._call("GetSipPort")
        return int(data[0]) if data else 0

    # -- event helpers -----------------------------------------------------

    def drain_events(self) -> List[Signal]:
        """Return and clear all buffered signals."""
        out: List[Signal] = []
        while True:
            try:
                out.append(self._events.get_nowait())
            except queue.Empty:
                break
        return out

    def _wait_for(self, predicate, timeout: float) -> Optional[Signal]:
        deadline = time.monotonic() + timeout
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                return None
            try:
                sig = self._events.get(timeout=remaining)
            except queue.Empty:
                return None
            if predicate(sig):
                return sig

    def wait_state(self, call_id: int, state: str, timeout: float = 10.0) -> bool:
        """Wait for CallStateChanged(call_id, state). Returns True if seen."""
        sig = self._wait_for(
            lambda s: s.member == "CallStateChanged"
            and len(s.data) >= 2 and int(s.data[0]) == call_id and s.data[1] == state,
            timeout,
        )
        return sig is not None

    def wait_dtmf(self, call_id: int, pattern: str, timeout: float = 10.0) -> bool:
        """Wait until DTMF received on ``call_id`` accumulates to ``pattern``."""
        collected: List[str] = []
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            sig = self._wait_for(
                lambda s: s.member == "DtmfReceived"
                and len(s.data) >= 2 and int(s.data[0]) == call_id,
                deadline - time.monotonic(),
            )
            if sig is None:
                return False
            collected.append(str(sig.data[1]))
            if "".join(collected).endswith(pattern):
                return True
        return False

    def wait_beep(
        self,
        call_id: int,
        frequency: Optional[float] = None,
        tolerance: float = 150.0,
        timeout: float = 10.0,
    ) -> Optional[BeepEvent]:
        """Wait for a BeepDetected signal, optionally matching a frequency."""
        def match(s: Signal) -> bool:
            if s.member != "BeepDetected" or len(s.data) < 4:
                return False
            if int(s.data[0]) != call_id:
                return False
            if frequency is not None and abs(float(s.data[1]) - frequency) > tolerance:
                return False
            return True

        sig = self._wait_for(match, timeout)
        if sig is None:
            return None
        return BeepEvent(call_id=int(sig.data[0]), frequency=float(sig.data[1]),
                         duration=float(sig.data[2]), level=float(sig.data[3]))

    def wait_hangup(self, call_id: int, timeout: float = 10.0) -> bool:
        """Wait for CallEnded(call_id, code). Returns True if seen."""
        sig = self._wait_for(
            lambda s: s.member == "CallEnded"
            and len(s.data) >= 1 and int(s.data[0]) == call_id,
            timeout,
        )
        return sig is not None

    def wait_incoming(self, timeout: float = 10.0) -> Optional[int]:
        """Wait for an IncomingCall signal; return its call id."""
        sig = self._wait_for(lambda s: s.member == "IncomingCall" and s.data, timeout)
        return int(sig.data[0]) if sig else None
