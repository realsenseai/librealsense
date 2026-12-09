# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# A known_issue(recycle=True) xfail recycles the device like a rerun does: the module fixtures are torn down,
# so the next test re-creates them. Without recycle=, with run=False, or when the known issue passes, the next test
# reuses them.
import pytest

pytestmark = [pytest.mark.device("D455")]

_module_setup_count = 0


@pytest.fixture(scope="module")
def counted_module_fixture(module_device_setup):
    global _module_setup_count
    _module_setup_count += 1
    yield _module_setup_count


@pytest.mark.known_issue("RSDEV-1", recycle=True)
def test_a_known_failure_recycles(counted_module_fixture):
    assert False, "known failure"


def test_b_after_recycle(counted_module_fixture):
    assert counted_module_fixture == 2, "the xfail with recycle=True re-creates the module fixtures"


@pytest.mark.known_issue("RSDEV-2")
def test_c_known_failure_keeps(counted_module_fixture):
    assert False, "known failure"


@pytest.mark.known_issue("RSDEV-3", recycle=True)
def test_d_known_issue_passes(counted_module_fixture):
    pass


@pytest.mark.known_issue("RSDEV-4", run=False, recycle=True)
def test_e_known_issue_not_run(counted_module_fixture):
    assert False, "not run"


def test_f_no_recycle(counted_module_fixture):
    assert counted_module_fixture == 2, "an xfail without recycle=, a run=False xfail and an xpass keep the module fixtures"
