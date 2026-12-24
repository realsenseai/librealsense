# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import pyrealsense2 as rs
import numpy as np

################################################################################################
def test_hole_filling_nearest_with_hole_above():
    # In nearest-from-around mode a hole whose pixel above is also a hole
    # must still be filled from its other valid neighbors.
    W = 5
    H = 5
    BPP = 2
    fps = 60

    intrinsics = rs.intrinsics()
    intrinsics.width = W
    intrinsics.height = H
    intrinsics.ppx = 0
    intrinsics.ppy = 0
    intrinsics.fx = 0
    intrinsics.fy = 0
    intrinsics.model = rs.distortion.none
    intrinsics.coeffs = [0, 0, 0, 0, 0]

    sd = rs.software_device()
    software_sensor = sd.add_sensor("software_sensor")
    software_sensor.add_read_only_option(rs.option.depth_units, 0.001)

    vs = rs.video_stream()
    vs.type = rs.stream.depth
    vs.index = 0
    vs.uid = 0
    vs.width = W
    vs.height = H
    vs.fps = fps
    vs.bpp = BPP
    vs.fmt = rs.format.z16
    vs.intrinsics = intrinsics
    software_sensor.add_video_stream(vs)

    profiles = software_sensor.get_stream_profiles()
    depth = profiles[0].as_video_stream_profile()

    sync = rs.syncer()
    software_sensor.open(profiles)
    software_sensor.start(sync)

    pixels = np.array([
        [1000,    0,    0, 1000, 1000],
        [1000,    0,    0, 1000, 1000],
        [1000,  700,    0, 1000, 1000],
        [1000,  800,  600, 1000, 1000],
        [1000, 1000, 1000, 1000, 1000],
    ], dtype=np.uint16)

    frame = rs.software_video_frame()
    frame.pixels = pixels.flatten()
    frame.bpp = BPP
    frame.stride = BPP * W
    frame.timestamp = 100.0
    frame.domain = rs.timestamp_domain.hardware_clock
    frame.frame_number = 1
    frame.profile = depth
    software_sensor.on_video_frame(frame)

    synced_f = sync.wait_for_frames()
    f = synced_f.get_depth_frame()

    hole_filling = rs.hole_filling_filter()
    # 2 = nearest from around
    hole_filling.set_option(rs.option.holes_fill, 2)
    filtered = hole_filling.process(f)

    result = np.asarray(filtered.get_data(), dtype=np.uint16).reshape(H, W)
    # (1, 2): valid neighbors are 700 (below-left); the pixel above is a hole.
    assert result[1, 2] == 700
    # (2, 2): nearest valid neighbor is 600 (below).
    assert result[2, 2] == 600
