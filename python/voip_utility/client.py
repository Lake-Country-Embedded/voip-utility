"""Synchronous client for one-shot ``voip-utility`` subcommands.

Replaces hand-rolled ``[binary, "-c", cfg, "call", "-a", ...]`` argv lists with
typed methods. Account config is defined in Python (:class:`VoipConfig`) and
passed to the tool inline via ``--config-json`` by default, so nothing needs to
be written to a config file on disk.
"""

from __future__ import annotations

import json
import os
import shutil
import subprocess
import tempfile
from pathlib import Path
from typing import Any, Dict, List, Optional, Sequence, Union

from .config import VoipConfig
from .results import Analysis, CommandResult

PathLike = Union[str, Path]

# Locations searched for the binary when none is given, in priority order.
_DEFAULT_BINARY_SEARCH = (
    # Built in-tree (this file is python/voip_utility/client.py -> repo build/).
    Path(__file__).resolve().parent.parent.parent / "build" / "voip-utility",
    Path("/usr/local/bin/voip-utility"),
    Path("/usr/bin/voip-utility"),
)


def find_binary(binary_path: Optional[PathLike] = None) -> Path:
    """Locate the ``voip-utility`` binary or raise ``FileNotFoundError``."""
    if binary_path:
        path = Path(binary_path)
        if path.exists():
            return path
        raise FileNotFoundError(f"voip-utility binary not found at: {binary_path}")

    for candidate in _DEFAULT_BINARY_SEARCH:
        if candidate.exists():
            return candidate

    on_path = shutil.which("voip-utility")
    if on_path:
        return Path(on_path)

    raise FileNotFoundError(
        "voip-utility binary not found. Build it with: "
        "meson setup build && ninja -C build"
    )


DTMF_METHODS = ("rfc4733", "inband", "info")


def signaling_args(
    dtmf_method: Optional[str] = None,
    dtmf_duration_ms: Optional[int] = None,
    dtmf_gap_ms: Optional[int] = None,
    dtmf_info_type: Optional[str] = None,
    detect_inband_dtmf: bool = False,
    follow_redirects: bool = False,
) -> List[str]:
    """Global CLI flags for DTMF sending/detection and redirect handling."""
    args: List[str] = []
    if dtmf_method:
        if dtmf_method not in DTMF_METHODS:
            raise ValueError(f"dtmf_method must be one of {DTMF_METHODS}, got {dtmf_method!r}")
        args += ["--dtmf-method", dtmf_method]
    if dtmf_duration_ms:
        args += ["--dtmf-duration", str(int(dtmf_duration_ms))]
    if dtmf_gap_ms is not None:
        args += ["--dtmf-gap", str(int(dtmf_gap_ms))]
    if dtmf_info_type:
        if dtmf_info_type not in ("dtmf-relay", "dtmf"):
            raise ValueError(f"dtmf_info_type must be 'dtmf-relay' or 'dtmf', got {dtmf_info_type!r}")
        args += ["--dtmf-info-type", dtmf_info_type]
    if detect_inband_dtmf:
        args.append("--detect-inband-dtmf")
    if follow_redirects:
        args.append("--follow-redirects")
    return args


def _parse_jsonl(text: str) -> List[Dict[str, Any]]:
    events: List[Dict[str, Any]] = []
    for line in text.splitlines():
        line = line.strip()
        if not line.startswith("{"):
            continue
        try:
            events.append(json.loads(line))
        except ValueError:
            continue
    return events


class ReceiveHandle:
    """Handle to a long-running ``receive`` process (a background answerer)."""

    def __init__(self, proc: subprocess.Popen, argv: Sequence[str]):
        self._proc = proc
        self.argv = list(argv)

    @property
    def pid(self) -> int:
        return self._proc.pid

    def running(self) -> bool:
        return self._proc.poll() is None

    def stop(self, timeout: float = 5.0) -> CommandResult:
        """Terminate the receiver and return its captured result."""
        if self._proc.poll() is None:
            self._proc.terminate()
            try:
                self._proc.wait(timeout=timeout)
            except subprocess.TimeoutExpired:
                self._proc.kill()
        return self.wait(timeout=timeout)

    def wait(self, timeout: Optional[float] = None) -> CommandResult:
        """Wait for the receiver to exit and return its result."""
        out, err = self._proc.communicate(timeout=timeout)
        rc = self._proc.returncode
        return CommandResult(
            command="receive",
            ok=(rc == 0),
            returncode=rc,
            stdout=out or "",
            stderr=err or "",
            events=_parse_jsonl(out or ""),
        )

    def __enter__(self) -> "ReceiveHandle":
        return self

    def __exit__(self, *exc: Any) -> None:
        if self.running():
            self.stop()


class VoipClient:
    """Drive ``voip-utility`` one-shot commands from Python.

    Parameters
    ----------
    config:
        The :class:`VoipConfig` whose accounts/settings back every command.
    binary_path:
        Explicit path to the binary; auto-discovered when omitted.
    config_mode:
        How the config reaches the tool: ``"inline"`` (``--config-json``,
        default; keeps secrets off disk), ``"stdin"`` (``-c -``), or ``"file"``
        (a temp file passed with ``-c``).
    """

    def __init__(
        self,
        config: VoipConfig,
        binary_path: Optional[PathLike] = None,
        recordings_dir: Optional[PathLike] = None,
        config_mode: str = "inline",
        sip_port: Optional[int] = None,
        codecs: Optional[str] = None,
        log_level: Optional[str] = None,
        dtmf_method: Optional[str] = None,
        dtmf_duration_ms: Optional[int] = None,
        dtmf_gap_ms: Optional[int] = None,
        dtmf_info_type: Optional[str] = None,
        detect_inband_dtmf: bool = False,
        follow_redirects: bool = False,
    ):
        if config_mode not in ("inline", "stdin", "file"):
            raise ValueError(f"invalid config_mode: {config_mode!r}")
        self.config = config
        self.binary_path = find_binary(binary_path)
        self.config_mode = config_mode
        self.sip_port = sip_port
        self.codecs = codecs
        self.log_level = log_level
        self.signaling = signaling_args(
            dtmf_method, dtmf_duration_ms, dtmf_gap_ms, dtmf_info_type,
            detect_inband_dtmf, follow_redirects)
        self.recordings_dir = Path(recordings_dir) if recordings_dir else None
        if self.recordings_dir:
            self.recordings_dir.mkdir(parents=True, exist_ok=True)
        self._temp_config: Optional[Path] = None

    # -- config plumbing ---------------------------------------------------

    def _config_file(self) -> Path:
        if self._temp_config is None or not self._temp_config.exists():
            fd, name = tempfile.mkstemp(suffix=".json", prefix="voip_config_")
            os.close(fd)
            self._temp_config = Path(name)
            self._temp_config.write_text(self.config.to_json(indent=2))
        return self._temp_config

    def _global_args(self) -> "tuple[List[str], Optional[str]]":
        """Build the leading global args. Returns (args, stdin_text)."""
        args: List[str] = []
        stdin_text: Optional[str] = None
        if self.config_mode == "inline":
            args += ["--config-json", self.config.to_json()]
        elif self.config_mode == "stdin":
            args += ["-c", "-"]
            stdin_text = self.config.to_json()
        else:  # file
            args += ["-c", str(self._config_file())]
        if self.log_level:
            args += ["-l", self.log_level]
        if self.sip_port is not None:
            args += ["--sip-port", str(self.sip_port)]
        if self.codecs:
            args += ["--codecs", self.codecs]
        args += self.signaling
        return args, stdin_text

    def build_argv(self, subcommand_args: Sequence[str], json_output: bool = False) -> "tuple[List[str], Optional[str]]":
        """Assemble the full argv (and any stdin) for a subcommand. Exposed for
        testing and for callers that want to run the tool themselves."""
        global_args, stdin_text = self._global_args()
        argv = [str(self.binary_path)] + global_args
        if json_output:
            argv.append("-j")
        argv += list(subcommand_args)
        return argv, stdin_text

    def _run(
        self,
        command: str,
        subcommand_args: Sequence[str],
        timeout: Optional[float],
        json_output: bool = False,
    ) -> CommandResult:
        argv, stdin_text = self.build_argv(subcommand_args, json_output=json_output)
        try:
            proc = subprocess.run(
                argv,
                input=stdin_text,
                capture_output=True,
                text=True,
                timeout=timeout,
            )
        except subprocess.TimeoutExpired as exc:
            return CommandResult(
                command=command,
                ok=False,
                returncode=-1,
                stdout=exc.stdout.decode() if isinstance(exc.stdout, bytes) else (exc.stdout or ""),
                stderr=f"timed out after {timeout}s",
            )
        return CommandResult(
            command=command,
            ok=(proc.returncode == 0),
            returncode=proc.returncode,
            stdout=proc.stdout,
            stderr=proc.stderr,
            events=_parse_jsonl(proc.stdout) if json_output else [],
        )

    def _resolve_out(self, path: Optional[PathLike]) -> Optional[str]:
        """Resolve a recording/output path against recordings_dir if relative."""
        if path is None:
            return None
        p = Path(path)
        if not p.is_absolute() and self.recordings_dir:
            p = self.recordings_dir / p
        return str(p)

    # -- commands ----------------------------------------------------------

    def register(
        self,
        account: Optional[str] = None,
        unregister: bool = False,
        timeout: int = 30,
        json_output: bool = True,
    ) -> CommandResult:
        args = ["register"]
        if account:
            args += ["-a", account]
        args += ["-t", str(int(timeout))]
        if unregister:
            args.append("--unregister")
        return self._run("register", args, timeout=timeout + 10, json_output=json_output)

    def call(
        self,
        account: str,
        uri: str,
        dtmf: Optional[str] = None,
        play: Optional[PathLike] = None,
        record: Optional[PathLike] = None,
        hangup_after: Optional[float] = None,
        dtmf_delay_ms: Optional[int] = None,
        play_delay_ms: Optional[int] = None,
        timeout: float = 60.0,
        json_output: bool = True,
    ) -> CommandResult:
        args = ["call", "-a", account, "-u", uri, "-t", str(int(timeout))]
        if dtmf:
            args += ["-d", dtmf]
            if dtmf_delay_ms is not None:
                args += ["-D", str(dtmf_delay_ms)]
        if play:
            args += ["-p", str(play)]
            if play_delay_ms is not None:
                args += ["-P", str(play_delay_ms)]
        record = self._resolve_out(record)
        if record:
            args += ["-r", record]
        if hangup_after is not None:
            args += ["-H", str(int(hangup_after))]
        return self._run("call", args, timeout=timeout + 15, json_output=json_output)

    def receive(
        self,
        account: str,
        auto_answer: bool = True,
        answer_delay_ms: Optional[int] = None,
        play: Optional[PathLike] = None,
        record: Optional[PathLike] = None,
        dtmf: Optional[str] = None,
        hangup_after: Optional[float] = None,
        reject: Optional[int] = None,
        timeout: float = 60.0,
        background: bool = False,
        json_output: bool = True,
    ) -> Union[CommandResult, ReceiveHandle]:
        """Wait for and answer an incoming call.

        With ``background=True`` returns a :class:`ReceiveHandle` immediately
        (the receiver keeps running until ``.stop()``); otherwise blocks and
        returns a :class:`CommandResult`. ``reject`` (a 300-699 SIP status)
        rejects the incoming call instead of answering it.
        """
        args = ["receive", "-a", account, "-t", str(int(timeout))]
        if reject is not None:
            args += ["--reject", str(reject)]
        elif auto_answer:
            args.append("--auto-answer")
        if answer_delay_ms is not None:
            args += ["--answer-delay", str(answer_delay_ms)]
        if play:
            args += ["-p", str(play)]
        record = self._resolve_out(record)
        if record:
            args += ["-r", record]
        if dtmf:
            args += ["-d", dtmf]
        if hangup_after is not None:
            args += ["-H", str(int(hangup_after))]

        if background:
            argv, stdin_text = self.build_argv(args, json_output=json_output)
            proc = subprocess.Popen(
                argv,
                stdin=subprocess.PIPE if stdin_text else None,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            if stdin_text:
                # Feed the stdin config and close so the tool proceeds.
                assert proc.stdin is not None
                proc.stdin.write(stdin_text)
                proc.stdin.close()
            return ReceiveHandle(proc, argv)

        return self._run("receive", args, timeout=timeout + 15, json_output=json_output)

    def analyze(
        self,
        wav: PathLike,
        beeps: bool = True,
        stats: bool = False,
        timeout: float = 60.0,
    ) -> Analysis:
        if not Path(wav).exists():
            raise FileNotFoundError(f"audio file not found: {wav}")
        # The analyze command stops scanning options at the positional file, so
        # the flags must precede it.
        args = ["analyze"]
        if beeps:
            args.append("--beeps")
        if stats:
            args.append("--stats")
        args.append(str(wav))
        # Run in JSON mode and consume the structured `analysis` object rather
        # than scraping human-readable log lines.
        result = self._run("analyze", args, timeout=timeout, json_output=True)
        for ev in result.events:
            if ev.get("type") == "analysis":
                return _analysis_from_json(str(wav), ev)
        # Fallback for older binaries that don't emit the JSON result.
        return _parse_analysis(str(wav), result.stdout + result.stderr)

    def run_test(
        self,
        scenario: Union[PathLike, "dict"],
        timeout: float = 90.0,
        json_output: bool = True,
    ) -> CommandResult:
        """Run a JSON test scenario via ``test -f``.

        ``scenario`` may be a path to a JSON file or a dict (written to a temp
        file). For a typed builder and per-step results, use
        :class:`~voip_utility.scenario.Scenario`, which calls this under the hood.
        """
        cleanup: Optional[Path] = None
        if isinstance(scenario, dict):
            fd, name = tempfile.mkstemp(suffix=".json", prefix="voip_scenario_")
            os.close(fd)
            cleanup = Path(name)
            cleanup.write_text(json.dumps(scenario, indent=2))
            test_file = str(cleanup)
        else:
            test_file = str(scenario)
        try:
            return self._run("test", ["test", "-f", test_file],
                             timeout=timeout, json_output=json_output)
        finally:
            if cleanup is not None:
                cleanup.unlink(missing_ok=True)

    def version(self) -> str:
        proc = subprocess.run([str(self.binary_path), "--version"],
                              capture_output=True, text=True)
        return proc.stdout.strip()

    def cleanup(self) -> None:
        if self._temp_config and self._temp_config.exists():
            self._temp_config.unlink(missing_ok=True)
            self._temp_config = None

    def __enter__(self) -> "VoipClient":
        return self

    def __exit__(self, *exc: Any) -> None:
        self.cleanup()


def _analysis_from_json(wav: str, event: Dict[str, Any]) -> Analysis:
    """Build an Analysis from the tool's structured ``analysis`` JSON event."""
    analysis = Analysis(file=wav, raw_stdout=json.dumps(event))
    if "beep_count" in event:
        analysis.beep_count = int(event["beep_count"])
    analysis.beeps = list(event.get("beeps", []))
    analysis.frequencies = [
        float(b["frequency_hz"]) for b in analysis.beeps if "frequency_hz" in b
    ]
    stats = event.get("stats") or {}
    if "peak_db" in stats:
        analysis.peak_db = float(stats["peak_db"])
    if "avg_frequency_hz" in stats:
        analysis.avg_freq_hz = float(stats["avg_frequency_hz"])
    return analysis


def _parse_analysis(wav: str, output: str) -> Analysis:
    """Parse the ``analyze`` command's log output into an Analysis.

    The command reports through the logger, so ``output`` should include stderr.
    Recognizes both the beep report (``Detected beeps: N`` / ``Beep #k ... @ FHz``)
    and the statistics report (``Peak level`` / ``Average frequency``).
    """
    import re

    analysis = Analysis(file=wav, raw_stdout=output)

    m = re.search(r"Detected beeps:\s*(\d+)", output)
    if m:
        analysis.beep_count = int(m.group(1))
    else:
        # Fall back to counting per-beep lines if the summary is absent.
        count = len(re.findall(r"Beep\s*#\d+", output))
        if count:
            analysis.beep_count = count

    # Per-beep frequencies appear as "@ 1000Hz" (the "8000 Hz" sample-rate note
    # has no '@' prefix, so it is not captured here).
    for m in re.finditer(r"@\s*([\d.]+)\s*Hz", output):
        analysis.frequencies.append(float(m.group(1)))

    m = re.search(r"Peak level:\s*(-?[\d.]+)\s*dB", output)
    if m:
        analysis.peak_db = float(m.group(1))

    m = re.search(r"Average frequency:\s*([\d.]+)\s*Hz", output)
    if m:
        analysis.avg_freq_hz = float(m.group(1))

    return analysis
