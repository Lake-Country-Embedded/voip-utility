"""Shared fixtures for the package's own test suite."""

import shutil

import pytest

from voip_utility.client import find_binary


@pytest.fixture(scope="session")
def built_binary():
    """Path to the built voip-utility binary; skips e2e tests if absent."""
    try:
        return find_binary()
    except FileNotFoundError as exc:
        pytest.skip(str(exc))


@pytest.fixture(scope="session")
def have_busctl():
    if shutil.which("busctl") is None:
        pytest.skip("busctl not installed (needed for the daemon)")
    return True
