"""Pytest plugin exposing voip-utility fixtures.

Registered as a ``pytest11`` entry point, so any project that installs this
package gets these fixtures automatically.

Provide accounts by overriding the ``voip_config`` fixture in your own
``conftest.py`` (typically built from your environment config), e.g.::

    @pytest.fixture(scope="session")
    def voip_config(environment_json):
        return VoipConfig.from_env_json(environment_json, repo_root=str(REPO_ROOT))

Then use ``voip_client`` (one-shot commands), ``voip_daemon`` (live D-Bus), and
``voip_scenario`` (step builder) in tests.
"""

from __future__ import annotations

from typing import Callable, Optional

import pytest

from .client import VoipClient, find_binary
from .config import VoipConfig
from .daemon import VoipDaemon
from .scenario import Endpoint, Scenario


@pytest.fixture(scope="session")
def voip_binary() -> str:
    """Path to the voip-utility binary; skips the test if it isn't built."""
    try:
        return str(find_binary())
    except FileNotFoundError as exc:
        pytest.skip(str(exc))


@pytest.fixture(scope="session")
def voip_config() -> VoipConfig:
    """The VoipConfig backing the client/daemon fixtures.

    Default implementation skips — override this in your conftest to supply
    real accounts (e.g. via ``VoipConfig.from_env_json``).
    """
    pytest.skip(
        "no voip_config provided; override the `voip_config` fixture in your "
        "conftest.py to supply SIP accounts"
    )


@pytest.fixture
def voip_client(voip_config: VoipConfig, voip_binary: str) -> VoipClient:
    """A ready :class:`VoipClient` for one-shot commands."""
    client = VoipClient(voip_config, binary_path=voip_binary)
    yield client
    client.cleanup()


@pytest.fixture
def voip_daemon_factory(voip_config: VoipConfig, voip_binary: str, tmp_path) -> Callable[..., VoipDaemon]:
    """Factory that starts (and auto-stops) live daemons.

    ``factory(config=None, bus="session")`` returns a started :class:`VoipDaemon`.
    """
    started = []

    def factory(config: Optional[VoipConfig] = None, bus: str = "session") -> VoipDaemon:
        daemon = VoipDaemon(
            config or voip_config,
            bus=bus,
            binary_path=voip_binary,
            log_file=tmp_path / f"voip_daemon_{len(started)}.log",
        )
        daemon.start()
        started.append(daemon)
        return daemon

    yield factory
    for daemon in started:
        daemon.stop()


@pytest.fixture
def voip_daemon(voip_daemon_factory: Callable[..., VoipDaemon]) -> VoipDaemon:
    """A single started live daemon backed by ``voip_config``."""
    return voip_daemon_factory()


@pytest.fixture
def voip_scenario() -> Callable[..., Scenario]:
    """Factory returning a :class:`Scenario`.

    ``factory(name, caller, receiver=None, timeout=60)`` where ``caller`` /
    ``receiver`` are :class:`Endpoint` instances or ``(account, uri)`` tuples.
    """
    def _endpoint(value) -> Endpoint:
        if isinstance(value, Endpoint):
            return value
        if isinstance(value, str):
            return Endpoint(account=value)
        account, uri = value
        return Endpoint(account=account, uri=uri)

    def factory(name, caller, receiver=None, timeout: float = 60.0) -> Scenario:
        return Scenario(
            name,
            caller=_endpoint(caller),
            receiver=_endpoint(receiver) if receiver is not None else None,
            timeout=timeout,
        )

    return factory
