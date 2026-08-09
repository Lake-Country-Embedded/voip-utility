"""Pythonic builder for voip-utility step-based test scenarios.

Build a call flow fluently in Python instead of hand-writing a JSON file, then
``.run(client)`` it. Serializes to the tool's step-engine format (a top-level
``steps`` array) and runs it via ``voip-utility test -f``, returning per-step
pass/fail parsed from the tool's JSONL events.

    Scenario("IVR", caller=Endpoint("alice", "sip:8000@pbx"),
                     receiver=Endpoint("bob", auto_answer=True)) \\
        .make_call(expect="accepted", timeout_ms=10000) \\
        .expect_state("connected", max_ms=5000) \\
        .expect_audio(min_level_db=-35, min_duration_ms=1500, window_ms=8000) \\
        .send_dtmf("1") \\
        .expect_beep(count=3, frequency=1000, window_ms=10000) \\
        .expect_hangup(max_ms=30000) \\
        .run(client)
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Any, Dict, List, Optional

from .results import ScenarioResult, StepResult

CALLER = "caller"
RECEIVER = "receiver"


@dataclass
class Endpoint:
    """One leg of a scenario (an account, and for the caller a target URI)."""

    account: str
    uri: Optional[str] = None
    auto_answer: bool = True

    def to_dict(self, *, is_caller: bool) -> Dict[str, Any]:
        d: Dict[str, Any] = {"account": self.account}
        if is_caller:
            if self.uri:
                d["uri"] = self.uri
        else:
            d["auto_answer"] = self.auto_answer
        return d


def _clean(**params: Any) -> Dict[str, Any]:
    return {k: v for k, v in params.items() if v is not None}


class Scenario:
    """A fluent builder for a step-based call-flow test."""

    def __init__(
        self,
        name: str,
        caller: Endpoint,
        receiver: Optional[Endpoint] = None,
        timeout: float = 60.0,
    ):
        self.name = name
        self.caller = caller
        self.receiver = receiver
        self.timeout = timeout
        self._steps: List[Dict[str, Any]] = []

    # -- step primitives ---------------------------------------------------

    def _add(self, action: str, role: str, **params: Any) -> "Scenario":
        step: Dict[str, Any] = {"action": action}
        if role != CALLER:
            step["role"] = role
        step.update(_clean(**params))
        self._steps.append(step)
        return self

    def make_call(
        self,
        expect: str = "accepted",
        timeout_ms: Optional[int] = None,
        label: Optional[str] = None,
        role: str = CALLER,
    ) -> "Scenario":
        return self._add("make_call", role, expect=expect, timeout_ms=timeout_ms, label=label)

    def answer(self, code: int = 200, role: str = RECEIVER, label: Optional[str] = None) -> "Scenario":
        return self._add("answer", role, code=code, label=label)

    def hangup(self, code: int = 200, role: str = CALLER, label: Optional[str] = None) -> "Scenario":
        return self._add("hangup", role, code=code, label=label)

    def wait(self, seconds: float, role: str = CALLER, label: Optional[str] = None) -> "Scenario":
        return self._add("wait", role, seconds=seconds, label=label)

    def send_dtmf(
        self,
        digits: str,
        inter_digit_ms: Optional[int] = None,
        role: str = CALLER,
        label: Optional[str] = None,
    ) -> "Scenario":
        return self._add("send_dtmf", role, digits=digits, inter_digit_ms=inter_digit_ms, label=label)

    def play_audio(self, file: str, role: str = CALLER, label: Optional[str] = None) -> "Scenario":
        return self._add("play_audio", role, file=file, label=label)

    def record_audio(self, file: str, role: str = CALLER, label: Optional[str] = None) -> "Scenario":
        return self._add("record_audio", role, file=file, label=label)

    def expect_state(
        self,
        state: str,
        min_ms: Optional[int] = None,
        max_ms: Optional[int] = None,
        role: str = CALLER,
        label: Optional[str] = None,
    ) -> "Scenario":
        return self._add("expect_state", role, state=state, min_ms=min_ms, max_ms=max_ms, label=label)

    def expect_dtmf(
        self,
        pattern: str,
        timeout_ms: Optional[int] = None,
        role: str = RECEIVER,
        label: Optional[str] = None,
    ) -> "Scenario":
        return self._add("expect_dtmf", role, pattern=pattern, timeout_ms=timeout_ms, label=label)

    def expect_beep(
        self,
        count: Optional[int] = None,
        frequency: Optional[float] = None,
        tolerance: Optional[float] = None,
        cadence_ms: Optional[int] = None,
        cadence_tolerance_ms: Optional[int] = None,
        window_ms: Optional[int] = None,
        role: str = CALLER,
        label: Optional[str] = None,
    ) -> "Scenario":
        return self._add(
            "expect_beep", role, count=count, frequency=frequency, tolerance=tolerance,
            cadence_ms=cadence_ms, cadence_tolerance_ms=cadence_tolerance_ms,
            window_ms=window_ms, label=label,
        )

    def expect_audio(
        self,
        min_level_db: Optional[float] = None,
        min_duration_ms: Optional[int] = None,
        window_ms: Optional[int] = None,
        role: str = CALLER,
        label: Optional[str] = None,
    ) -> "Scenario":
        return self._add(
            "expect_audio", role, min_level_db=min_level_db,
            min_duration_ms=min_duration_ms, window_ms=window_ms, label=label,
        )

    def expect_hangup(
        self,
        min_ms: Optional[int] = None,
        max_ms: Optional[int] = None,
        role: str = CALLER,
        label: Optional[str] = None,
    ) -> "Scenario":
        return self._add("expect_hangup", role, min_ms=min_ms, max_ms=max_ms, label=label)

    def step(self, action: str, role: str = CALLER, **params: Any) -> "Scenario":
        """Escape hatch: append an arbitrary step (for actions not yet wrapped)."""
        return self._add(action, role, **params)

    # -- output ------------------------------------------------------------

    def to_dict(self) -> Dict[str, Any]:
        if not self._steps:
            raise ValueError(f"scenario {self.name!r} has no steps")
        d: Dict[str, Any] = {
            "name": self.name,
            "timeout": self.timeout,
            "caller": self.caller.to_dict(is_caller=True),
        }
        if self.receiver is not None:
            d["receiver"] = self.receiver.to_dict(is_caller=False)
        d["steps"] = self._steps
        return d

    def run(self, client: "Any", timeout: Optional[float] = None) -> ScenarioResult:
        """Run this scenario via ``client.run_test`` and return a ScenarioResult."""
        result = client.run_test(
            self.to_dict(),
            timeout=(timeout if timeout is not None else self.timeout + 30),
            json_output=True,
        )
        steps = [
            StepResult(
                name=e.get("step", e.get("name", "")),
                passed=bool(e.get("passed")),
                reason=e.get("reason", "") or "",
            )
            for e in result.events
            if e.get("type") == "step_completed"
        ]
        return ScenarioResult(
            name=self.name,
            passed=result.ok,
            returncode=result.returncode,
            steps=steps,
            stdout=result.stdout,
            stderr=result.stderr,
        )
