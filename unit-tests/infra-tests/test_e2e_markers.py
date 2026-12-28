# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

"""
E2E: Verify all custom markers are registered without warnings.

Uses the real conftest.py via subprocess — if a marker registration is
removed or renamed, these tests fail.
"""

from helpers import run_e2e, assert_outcomes


class TestMarkerRegistration:

    def test_all_markers(self):
        rc, out, *_ = run_e2e("pytest-markers-all.py",
                              "--context", "nightly", "-W", "error::pytest.PytestUnknownMarkWarning")
        assert_outcomes(out, passed=1)

    def test_device_marker(self):
        rc, out, *_ = run_e2e("pytest-markers-device.py",
                              "-W", "error::pytest.PytestUnknownMarkWarning")
        assert_outcomes(out, passed=1)

    def test_known_issue_run_false_stops_before_the_test_fixtures(self):
        """known_issue(run=False) xfails the matching camera before the test's own fixtures use it; other cameras run."""
        rc, out, tracking = run_e2e("pytest-known-issue-no-run.py")
        assert_outcomes(out, passed=1, xfailed=1, error=0, errors=0)
        log = tracking["logs"]["pytest-known-issue-no-run_D455-111.log"]
        assert log.index("Test: ") < log.index("RSDEV-1 - gets stuck")  # the reason is logged under its test's header
