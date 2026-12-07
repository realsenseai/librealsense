# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Runs the 'calibration' tests of realsense-viewer-tests (tools/realsense-viewer/tests/).
# One file per test category, so each category starts on a freshly power-cycled camera.

from viewer_helper import viewer_marks, run_viewer_category

pytestmark = viewer_marks( "D400*", "D500*" )


def test_realsense_viewer_calibration( module_device_setup, test_device ):
    run_viewer_category( test_device[0], 'calibration' )
