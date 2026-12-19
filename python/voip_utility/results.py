"""Typed result objects returned by the client, scenario runner and daemon."""

from __future__ import annotations

from dataclasses import dataclass, field
from typing import Any, Dict, List, Optional


@dataclass
class CommandResult:
    """Outcome of a one-shot ``voip-utility`` subcommand invocation.

    ``ok`` follows the tool's exit-code contract (0 = success/passed,
    non-zero = error/failed). ``stdout``/``stderr`` are captured for
    diagnostics, and ``events`` holds any JSONL objects parsed from stdout when
    the command was run with ``json=True``.
    """

    command: str
    ok: bool
    returncode: int
    stdout: str = ""
    stderr: str = ""
    events: List[Dict[str, Any]] = field(default_factory=list)

    #: Terminal summary event types, newest-relevant last.
    _SUMMARY_TYPES = ("call_result", "registration_result", "analysis")

    def __bool__(self) -> bool:
        return self.ok

    def events_of(self, event_type: str) -> List[Dict[str, Any]]:
        """Return parsed JSONL events whose ``type`` matches ``event_type``."""
        return [e for e in self.events if e.get("type") == event_type]

    @property
    def dtmf_events(self) -> List[Dict[str, Any]]:
        """Received digits from the summary, in order: ``{"digit", "method",
        "duration_ms"}`` with method rfc4733, inband or info and duration -1
        when unknown."""
        summary = self.summary or {}
        return list(summary.get("dtmf_events") or [])

    @property
    def summary(self) -> Optional[Dict[str, Any]]:
        """The command's final structured result event (from ``-j``), if any.

        For ``call``/``receive`` this is the ``call_result`` object (success,
        connected, call_id, connect_time_sec, duration_sec, hangup_code, codec,
        dtmf_sent/received, recording); for ``register`` it is
        ``registration_result``. Returns ``None`` if the command was not run in
        JSON mode or emitted no summary.
        """
        for event in reversed(self.events):
            if event.get("type") in self._SUMMARY_TYPES:
                return event
        return None


@dataclass
class StepResult:
    """Result of a single step in a scenario run (from ``step_completed``)."""

    name: str
    passed: bool
    reason: str = ""


@dataclass
class ScenarioResult:
    """Result of running a :class:`~voip_utility.scenario.Scenario`."""

    name: str
    passed: bool
    returncode: int
    steps: List[StepResult] = field(default_factory=list)
    stdout: str = ""
    stderr: str = ""

    def __bool__(self) -> bool:
        return self.passed

    @property
    def failed_step(self) -> Optional[StepResult]:
        """The first step that failed, if any (the tool stops on first miss)."""
        for step in self.steps:
            if not step.passed:
                return step
        return None


@dataclass
class Analysis:
    """Structured result of the ``analyze`` command."""

    file: str
    beep_count: Optional[int] = None
    frequencies: List[float] = field(default_factory=list)
    beeps: List[Dict[str, Any]] = field(default_factory=list)  # full per-beep detail
    peak_db: Optional[float] = None
    avg_freq_hz: Optional[float] = None
    raw_stdout: str = ""


@dataclass
class BeepEvent:
    """A ``BeepDetected`` D-Bus signal."""

    call_id: int
    frequency: float
    duration: float
    level: float


@dataclass
class CallInfo:
    """A row from ``ListCalls`` / the result of ``GetCall``."""

    call_id: int
    state: str
    remote_uri: str
    account: str
