"""End-to-end self-tests: drive the real binary peer-to-peer (no PBX).

These reuse the checks in :mod:`voip_utility.selftest` (the same logic behind the
``voip-utility-selftest`` command) so there is a single source of truth. They
skip automatically when the binary (or busctl, for the daemon check) is absent.
"""

import pytest

from voip_utility import selftest

pytestmark = pytest.mark.e2e


@pytest.mark.parametrize("check", selftest.CHECKS, ids=lambda c: c.__name__)
def test_selftest_check(check, built_binary):
    result = check(built_binary)
    if result.skipped:
        pytest.skip(result.detail)
    assert result.ok, result.detail
