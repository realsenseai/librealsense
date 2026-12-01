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


class TestKnownIssue:

    def test_dual_rgb_spec_xfails_only_the_dual_rgb_run(self):
        """known_issue(device="Dual RGB") matches the '-dual-rgb' test instance, not the camera serial both runs share."""
        rc, out, *_ = run_e2e("pytest-known-issue-dual-rgb.py")
        assert_outcomes(out, failed=1, xfailed=1)
        assert "[D515-555] FAILED" in out and "[D515 Dual RGB-555-dual-rgb] XFAIL" in out, out
