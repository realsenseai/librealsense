# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Prints the pose of the on-device tracker (D585 over USB or GMSL). Enabling only the pose is enough: the firmware runs color
# and depth for the tracker itself. Pose axes: x right, y down, z forward (as the camera streams).
# Velocities are in the body (camera) frame; acceleration and mapper confidence are not provided.
# The pose timestamp is in the domain of the color and depth timestamps (global time by default), for matching.

import math
import pyrealsense2 as rs

PRINT_HZ = 10
# Translation variances: the diagonal of the first 3x3 block of the 6x6 covariance, stored as its upper triangle row by row
COV_TX, COV_TY, COV_TZ = 0, 6, 11

ctx = rs.context()
dev = next((d for d in ctx.query_devices()
            if any(p.stream_type() == rs.stream.pose for s in d.query_sensors() for p in s.get_stream_profiles())), None)
if not dev:
    raise SystemExit('No device with a pose stream (D585 over USB or GMSL) found')
cfg = rs.config()
cfg.enable_device(dev.get_info(rs.camera_info.serial_number))
cfg.enable_stream(rs.stream.pose, rs.format.six_dof, 200)
pipe = rs.pipeline(ctx)
pipe.start(cfg)
reset_count = None  # none seen yet
try:
    while True:  # until Ctrl+C
        frames = pipe.wait_for_frames()
        pf = frames.get_pose_frame()
        if not pf:
            continue
        # The tracker restarted (e.g. when Object Detection or Occupancy opened): poses are in a new world frame
        resets = pf.get_frame_metadata(rs.frame_metadata_value.tracker_reset_count)
        if reset_count is not None and resets != reset_count:
            print(f'#{pf.frame_number} tracker reset: the world frame starts again')
        reset_count = resets
        if pf.frame_number % max(1, pf.profile.fps() // PRINT_HZ):
            continue
        state = rs.tracker_state(pf.get_frame_metadata(rs.frame_metadata_value.tracker_state))
        error = rs.tracker_error(pf.get_frame_metadata(rs.frame_metadata_value.tracker_error))
        if state != rs.tracker_state.running:
            # Until RUNNING, frames still arrive with an identity pose
            print(f'#{pf.frame_number} {state} {error}')
            continue
        p = pf.get_pose_data()
        c = pf.get_pose_covariance()
        sigma = math.sqrt(c.pose[COV_TX] + c.pose[COV_TY] + c.pose[COV_TZ]) if c.valid else 0
        t, q = p.translation, p.rotation
        print(f'#{pf.frame_number} t=({t.x:.3f}, {t.y:.3f}, {t.z:.3f}) m q=({q.x:.3f}, {q.y:.3f}, {q.z:.3f}, {q.w:.3f}) '
              f'confidence={rs.tracker_confidence(p.tracker_confidence)} sigma_t={sigma:.3f} m {error}')
except KeyboardInterrupt:
    pass
finally:
    pipe.stop()
