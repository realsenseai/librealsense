# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Model the D515 ('555') as a D585 that switches to dual RGB, so device_each adds a '555-dual-rgb' run.
# Patched at import, during collection; the switch itself is a no-op here.
from rspy import d585_config
d585_config.DUAL_RGB_NAMES['D515'] = 'D515 Dual RGB'
d585_config.can_toggle = lambda device: device.name == 'D515'
d585_config.setup = lambda serial: None

import pytest


@pytest.mark.device_each("D515")
@pytest.mark.known_issue("RSDEV-1", device="Dual RGB")
def test_fails():
    assert False
