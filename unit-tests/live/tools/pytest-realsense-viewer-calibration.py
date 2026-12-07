# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Runs the realsense-viewer-tests category named by this file, on a freshly power-cycled camera.
# The test itself is in viewer_helper; importing it is what makes pytest collect it here.
from viewer_helper import viewer_marks, test_realsense_viewer

pytestmark = viewer_marks( "D400*", "D500*" )
