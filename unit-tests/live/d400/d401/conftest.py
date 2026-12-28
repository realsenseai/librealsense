# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import pytest
import d401_helper as helper


@pytest.fixture( scope="module", autouse=True )
def drain_fw_log( test_device ):
    dev, _ = test_device
    helper.read_fw_log( dev )   # drop the boot records: a full log drops new ones
