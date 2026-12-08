# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

"""
E2E: Device hub port management and skip/fail behavior.

Tests that module_device_setup:
- Calls enable_only with the correct serials and recycle flag
- Reuses devices across tests in the same module without re-enabling
- Fails when @device has no match, skips when @device_each has no match
- Skips when all candidates are excluded (via marker or CLI)
"""

from helpers import run_e2e, assert_outcomes


class TestDevicePortManagement:

    def test_device_marker_enables_correct_port(self):
        """@device('D455') enables the device (recycle=False -- the power cycle is
        teardown-disable + setup-enable, so setup itself doesn't recycle)."""
        rc, out, tracking = run_e2e("pytest-device-setup.py", "-k", "test_d455 and not excluded")
        assert_outcomes(out, passed=1)
        assert len(tracking["enable_only_calls"]) == 1
        assert tracking["enable_only_calls"][0]['serials'] == ['111']
        assert tracking["enable_only_calls"][0]['recycle'] is False

    def test_hubless_recycles_via_hw_reset(self):
        """On a hub-less bench (e.g. Jetson) teardown-disable is a no-op, so setup MUST recycle --
        enable_only(recycle=True) falls back to hardware_reset. pytest-hubless-setup.py patches
        devices.hub to None to exercise the no-hub branch of the conftest recycle decision."""
        rc, out, tracking = run_e2e("pytest-hubless-setup.py")
        assert_outcomes(out, passed=1)
        assert len(tracking["enable_only_calls"]) == 1
        assert tracking["enable_only_calls"][0]['recycle'] is True

    def test_port_already_on_recycles(self):
        """With a hub, setup expects the device OFF (prev teardown disabled it). If a required port
        is still powered -- a skipped/crashed teardown -- setup recycles it clean instead of reusing
        a stale state. pytest-port-already-on.py patches any_port_powered -> True for this branch."""
        rc, out, tracking = run_e2e("pytest-port-already-on.py")
        assert_outcomes(out, passed=1)
        assert len(tracking["enable_only_calls"]) == 1
        assert tracking["enable_only_calls"][0]['recycle'] is True

    def test_device_each_enables_one_port_per_test(self):
        """@device_each('D400*') should call enable_only once per device (recycle=False)."""
        rc, out, tracking = run_e2e("pytest-each-setup.py", "-k", "test_d400 and not d999")
        assert_outcomes(out, passed=3)
        assert len(tracking["enable_only_calls"]) == 3
        serials_enabled = [c['serials'][0] for c in tracking["enable_only_calls"]]
        assert set(serials_enabled) == {'111', '222', '777'}
        assert all(c['recycle'] is False for c in tracking["enable_only_calls"])
        assert all(len(c['serials']) == 1 for c in tracking["enable_only_calls"])

    def test_second_test_same_device_no_recycle(self):
        """Two tests on the same device: first recycles, second reuses (no enable_only call)."""
        rc, out, tracking = run_e2e("pytest-port-reuse.py")
        assert_outcomes(out, passed=2)
        assert len(tracking["enable_only_calls"]) == 1

    def test_no_device_marker_no_enable(self):
        """Tests without device markers should not call enable_only."""
        rc, out, tracking = run_e2e("pytest-device-setup.py", "-k", "test_no_markers")
        assert_outcomes(out, passed=1)
        assert len(tracking["enable_only_calls"]) == 0

    def test_device_no_match_fails_without_enabling(self):
        """@device('D999') with no match should fail and never call enable_only."""
        rc, out, tracking = run_e2e("pytest-device-setup.py", "-k", "test_d999_no_match")
        assert_outcomes(out, error=1)
        # Pytest's short summary line gets truncated by terminal width once the
        # MISSING-D999 parametrize ID is included in the test name, so look for
        # the parametrize ID itself — it only appears when the missing-device
        # sentinel path fired.
        assert "MISSING-D999" in out
        assert len(tracking["enable_only_calls"]) == 0

    def test_device_each_no_match_skips_without_enabling(self):
        """@device_each('D999') with no match should skip and never call enable_only."""
        rc, out, tracking = run_e2e("pytest-each-setup.py", "-k", "test_d999_no_match")
        assert_outcomes(out, skipped=1)
        assert len(tracking["enable_only_calls"]) == 0

    def test_device_skips_when_all_excluded_by_marker(self):
        """@device('D455') + @device_exclude('D455') → skip (excluded via marker)."""
        rc, out, tracking = run_e2e("pytest-device-setup.py", "-k", "test_d455_excluded")
        assert_outcomes(out, skipped=1)
        assert len(tracking["enable_only_calls"]) == 0

    def test_device_each_skips_when_all_excluded_by_cli(self):
        """@device_each('D455') + --exclude-device D455 → skip (excluded via CLI)."""
        rc, out, tracking = run_e2e("pytest-each-setup.py", "-k", "test_d455_excluded", "--exclude-device", "D455")
        assert_outcomes(out, skipped=1)
        assert len(tracking["enable_only_calls"]) == 0

    def test_unmet_requires_skips_without_enabling(self):
        """requires(fw=) below the camera's minimum → skip that camera before its port is powered;
        the cameras that meet it (or have no minimum listed) are enabled and run."""
        rc, out, tracking = run_e2e("pytest-requires.py")
        assert_outcomes(out, passed=2, skipped=1)
        assert "D455 FW 7.61.47150.17821 is below the required 7.62" in tracking["logs"]["pytest-requires_D455-111.log"]
        assert sorted(c['serials'][0] for c in tracking["enable_only_calls"]) == ['222', '777']

    def test_device_each_no_match_still_collected(self):
        """@device_each('D999') with no match: test is parametrized with a SKIP
        sentinel and skipped — even if the test body doesn't consume any device
        fixture directly. ``module_device_setup`` is ``autouse=True`` so it runs
        for every test in a device-marked module, inspects the sentinel, and
        skips."""
        rc, out, *_ = run_e2e("pytest-each.py", "-k", "test_d999_no_match")
        assert_outcomes(out, skipped=1)

    def test_d585_config_runs_one_camera_in_both_modes(self):
        """Every test on a switchable camera also runs on it in dual RGB, after all the dedicated sensor runs (a test that excludes
        "Dual RGB" does not); the camera is switched to dual RGB for those and back to dedicated sensor once, at the end.
        A known_issue on "Dual RGB" xfails only the dual RGB run."""
        rc, out, tracking = run_e2e("pytest-config-variant.py")
        assert_outcomes(out, passed=5, xfailed=1)
        assert out.index("test_runs_in_both_modes[D455 Dual RGB-111-dual-rgb]") > out.index("test_other_camera_untouched[D435-222]")
        assert tracking["ensure_calls"] == [['111', 'dedicated_sensor'], ['111', 'dual_rgb'], ['111', 'dedicated_sensor']]
