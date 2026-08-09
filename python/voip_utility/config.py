"""Python-native voip-utility configuration.

These dataclasses mirror the JSON config schema that the ``voip-utility`` binary
reads (see the project README's *Configuration* section and
``src/config/config.c``). Build them in Python and hand them to
:class:`~voip_utility.client.VoipClient` / :class:`~voip_utility.daemon.VoipDaemon`;
the config is passed to the tool inline (``--config-json``), so accounts and
credentials never need to be written to a file on disk.
"""

from __future__ import annotations

import json
from dataclasses import dataclass, field
from typing import Any, Dict, List, Mapping, Optional, Sequence

# The C tool stores accounts in a fixed-size array; keep the Python side honest.
MAX_ACCOUNTS = 8

TRANSPORTS = ("udp", "tcp", "tls")
SRTP_MODES = ("disabled", "optional", "mandatory")


@dataclass
class SipAccount:
    """A single SIP account, mirroring ``vu_account_config_t``.

    Only ``id``, ``username`` and ``server`` are required. Fields left as
    ``None`` are omitted from the emitted JSON so the tool applies its own
    defaults.
    """

    id: str
    username: str
    server: str
    password: str = ""
    port: int = 5060
    transport: str = "udp"
    srtp: str = "disabled"
    realm: Optional[str] = None
    display_name: Optional[str] = None
    proxy: Optional[str] = None          # outbound proxy URI (e.g. RingCentral)
    auth_id: Optional[str] = None        # auth ID when it differs from username
    use_sips: Optional[bool] = None      # TLS: sips: scheme vs ;transport=tls
    reg_timeout_sec: Optional[int] = None
    reg_retry_interval_sec: Optional[int] = None
    enabled: bool = True
    register: bool = True                # False -> local/peer-to-peer account

    def __post_init__(self) -> None:
        if self.transport not in TRANSPORTS:
            raise ValueError(
                f"account {self.id!r}: transport must be one of {TRANSPORTS}, "
                f"got {self.transport!r}"
            )
        if self.srtp not in SRTP_MODES:
            raise ValueError(
                f"account {self.id!r}: srtp must be one of {SRTP_MODES}, "
                f"got {self.srtp!r}"
            )

    def to_dict(self) -> Dict[str, Any]:
        d: Dict[str, Any] = {
            "id": self.id,
            "username": self.username,
            "server": self.server,
            "password": self.password,
            "port": self.port,
            "transport": self.transport,
            "srtp": self.srtp,
            "enabled": self.enabled,
        }
        # "register" is only meaningful when False (a local/P2P account).
        if not self.register:
            d["register"] = False
        for key in ("realm", "display_name", "proxy", "auth_id", "use_sips",
                    "reg_timeout_sec", "reg_retry_interval_sec"):
            value = getattr(self, key)
            if value is not None:
                d[key] = value
        return d


@dataclass
class TlsConfig:
    """TLS certificate settings, mirroring the ``tls`` config block."""

    ca_file: Optional[str] = None
    cert_file: Optional[str] = None
    key_file: Optional[str] = None
    verify_server: bool = False

    def to_dict(self) -> Dict[str, Any]:
        d: Dict[str, Any] = {"verify_server": self.verify_server}
        if self.ca_file:
            d["ca_file"] = self.ca_file
        if self.cert_file:
            d["cert_file"] = self.cert_file
        if self.key_file:
            d["key_file"] = self.key_file
        return d


@dataclass
class BeepConfig:
    """Beep-detection tuning, mirroring the ``beep_detection`` block."""

    min_level_db: Optional[float] = None
    min_duration_sec: Optional[float] = None
    max_duration_sec: Optional[float] = None
    target_freq_hz: Optional[float] = None
    freq_tolerance_hz: Optional[float] = None
    gap_duration_sec: Optional[float] = None

    def to_dict(self) -> Dict[str, Any]:
        return {k: v for k, v in {
            "min_level_db": self.min_level_db,
            "min_duration_sec": self.min_duration_sec,
            "max_duration_sec": self.max_duration_sec,
            "target_freq_hz": self.target_freq_hz,
            "freq_tolerance_hz": self.freq_tolerance_hz,
            "gap_duration_sec": self.gap_duration_sec,
        }.items() if v is not None}


@dataclass
class AudioConfig:
    """Audio settings, mirroring the ``audio`` block."""

    sample_rate: int = 16000
    frame_duration_ms: int = 20
    default_codec: str = "PCMU"

    def to_dict(self) -> Dict[str, Any]:
        return {
            "sample_rate": self.sample_rate,
            "frame_duration_ms": self.frame_duration_ms,
            "default_codec": self.default_codec,
        }


@dataclass
class VoipConfig:
    """A complete voip-utility configuration document."""

    accounts: List[SipAccount] = field(default_factory=list)
    tls: Optional[TlsConfig] = None
    beep_detection: Optional[BeepConfig] = None
    audio: Optional[AudioConfig] = None
    recordings_dir: Optional[str] = None
    tests_dir: Optional[str] = None
    log_level: Optional[str] = None
    json_output: Optional[bool] = None

    def account(self, account_id: str) -> SipAccount:
        """Return the account with ``account_id`` or raise ``KeyError``."""
        for acc in self.accounts:
            if acc.id == account_id:
                return acc
        raise KeyError(f"no account with id {account_id!r}")

    def to_dict(self) -> Dict[str, Any]:
        if len(self.accounts) > MAX_ACCOUNTS:
            raise ValueError(
                f"voip-utility supports at most {MAX_ACCOUNTS} accounts "
                f"(VU_MAX_ACCOUNTS); got {len(self.accounts)}"
            )
        ids = [a.id for a in self.accounts]
        dupes = {i for i in ids if ids.count(i) > 1}
        if dupes:
            raise ValueError(f"duplicate account id(s): {sorted(dupes)}")

        d: Dict[str, Any] = {"accounts": [a.to_dict() for a in self.accounts]}
        if self.tls is not None:
            d["tls"] = self.tls.to_dict()
        if self.beep_detection is not None:
            d["beep_detection"] = self.beep_detection.to_dict()
        if self.audio is not None:
            d["audio"] = self.audio.to_dict()
        for key in ("recordings_dir", "tests_dir", "log_level", "json_output"):
            value = getattr(self, key)
            if value is not None:
                d[key] = value
        return d

    def to_json(self, *, indent: Optional[int] = None) -> str:
        """Serialize to the exact JSON string the tool consumes."""
        return json.dumps(self.to_dict(), indent=indent)

    @classmethod
    def from_env_json(
        cls,
        env: Mapping[str, Any],
        *,
        accounts_key: str = "tester_accounts",
        include: Optional[Sequence[str]] = None,
        repo_root: Optional[str] = None,
    ) -> "VoipConfig":
        """Build a config from the monorepo ``environment.json`` structure.

        Mirrors the logic in the repo's root ``voip_config_file`` fixture:
        pulls SIP accounts from ``sip_accounts[accounts_key]``, resolves each
        account's ``server`` name through the top-level ``sip_servers`` map, and
        picks the TLS vs plain port accordingly. ``include`` optionally filters
        to a subset of account ids. ``repo_root`` (if given) is prefixed onto the
        relative TLS certificate paths.
        """
        servers = env.get("sip_servers", {})
        primary = servers.get("primary", {})
        sip_accounts = env.get("sip_accounts", {})
        raw_accounts = sip_accounts.get(accounts_key, [])

        accounts: List[SipAccount] = []
        for acct in raw_accounts:
            if include is not None and acct["id"] not in include:
                continue
            server_name = acct.get("server", "primary")
            server_host = servers.get(server_name, {}).get("host", server_name)
            transport = acct.get("transport", "udp")
            if transport == "tls":
                port = primary.get("tls_port", 5061)
            else:
                port = primary.get("port", 5060)
            accounts.append(SipAccount(
                id=acct["id"],
                username=acct["username"],
                password=acct.get("password", ""),
                server=server_host,
                port=port,
                transport=transport,
                srtp=acct.get("srtp", "disabled"),
                reg_timeout_sec=acct.get("reg_timeout_sec", 300),
            ))

        tls: Optional[TlsConfig] = None
        tls_raw = env.get("tls", {})
        if tls_raw.get("ca_file"):
            def _p(rel: str) -> str:
                if repo_root and rel and not rel.startswith("/"):
                    return f"{repo_root.rstrip('/')}/{rel}"
                return rel
            tls = TlsConfig(
                ca_file=_p(tls_raw["ca_file"]),
                cert_file=_p(tls_raw.get("host_cert_file", "")) or None,
                key_file=_p(tls_raw.get("host_key_file", "")) or None,
                verify_server=tls_raw.get("verify_server", True),
            )

        return cls(accounts=accounts, tls=tls)
