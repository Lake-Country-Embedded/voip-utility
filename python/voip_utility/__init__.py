"""Python bindings and pytest helpers for the voip-utility SIP testing tool.

Three layers, all backed by the same Python-defined :class:`VoipConfig`:

* :class:`VoipClient` — typed one-shot commands (call/receive/register/analyze).
* :class:`Scenario` — a fluent builder for step-based call-flow tests, run via
  the tool's ``test -f`` engine with per-step pass/fail results.
* :class:`VoipDaemon` — a live, event-driven client of the D-Bus daemon for
  interactive flows that await signals inline with assertions.
"""

from __future__ import annotations

from .config import (
    AudioConfig,
    BeepConfig,
    MAX_ACCOUNTS,
    SipAccount,
    TlsConfig,
    VoipConfig,
)
from .client import ReceiveHandle, VoipClient, find_binary
from .daemon import DaemonError, Signal, VoipDaemon
from .results import (
    Analysis,
    BeepEvent,
    CallInfo,
    CommandResult,
    ScenarioResult,
    StepResult,
)
from .scenario import CALLER, RECEIVER, Endpoint, Scenario

__version__ = "0.1.0"

__all__ = [
    # config
    "SipAccount", "TlsConfig", "BeepConfig", "AudioConfig", "VoipConfig", "MAX_ACCOUNTS",
    # client
    "VoipClient", "ReceiveHandle", "find_binary",
    # scenario
    "Scenario", "Endpoint", "CALLER", "RECEIVER",
    # daemon
    "VoipDaemon", "Signal", "DaemonError",
    # results
    "CommandResult", "ScenarioResult", "StepResult", "Analysis", "BeepEvent", "CallInfo",
]
