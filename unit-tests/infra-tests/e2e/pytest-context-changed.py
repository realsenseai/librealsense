# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# --context "changed:<this file>": its nightly tests run and see 'nightly' in test_context_var.
import pytest

@pytest.mark.context("nightly")
def test_nightly_only():
    pass

@pytest.mark.context("weekly")
def test_weekly_only():
    pass

def test_scales_as_nightly(test_context_var):
    assert "nightly" in test_context_var
