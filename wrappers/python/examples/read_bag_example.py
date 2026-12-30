## License: Apache 2.0. See LICENSE file in root directory.
## Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
#####################################################
##               Read bag from file                ##
#####################################################

import argparse
import csv
import sys

import pyrealsense2 as rs


def write_timestamps(pipeline, playback, output):
    """Write the recorded depth timestamps, including frames queued at EOF."""
    writer = csv.writer(output, lineterminator="\n")
    writer.writerow(["frame_number", "timestamp_ms", "timestamp_domain"])
    while True:
        available, frames = pipeline.try_wait_for_frames(1000)
        if not available:
            if playback.current_status() == rs.playback_status.stopped:
                return
            raise RuntimeError("Timed out waiting for a recorded depth frame")

        depth = frames.get_depth_frame()
        if depth:
            writer.writerow([depth.frame_number, depth.timestamp, depth.get_frame_timestamp_domain().name])


def display_depth(pipeline):
    import cv2
    import numpy as np

    cv2.namedWindow("Depth Stream", cv2.WINDOW_AUTOSIZE)
    try:
        colorizer = rs.colorizer()
        while True:
            frames = pipeline.wait_for_frames()
            depth = frames.get_depth_frame()
            if depth:
                color = colorizer.colorize(depth)
                cv2.imshow("Depth Stream", np.asanyarray(color.get_data()))
            if cv2.waitKey(1) == 27:
                return
    finally:
        cv2.destroyWindow("Depth Stream")


def main(argv=None):
    parser = argparse.ArgumentParser(description="Read a recorded Z16 depth stream.")
    parser.add_argument("-i", "--input", required=True, help="Path to the .bag or .db3 recording")
    parser.add_argument("--timestamps", action="store_true",
                        help="Write depth frame timestamps as CSV to stdout once, without a window")
    args = parser.parse_args(argv)

    pipeline = rs.pipeline()
    config = rs.config()
    config.enable_device_from_file(args.input, not args.timestamps)
    # Use the recording's frame rate, including streams recorded below or above 30 FPS.
    config.enable_stream(rs.stream.depth, rs.format.z16, 0)
    if args.timestamps:
        # Configure playback before starting so the first frames are also read offline.
        playback = config.resolve(pipeline).get_device().as_playback()
        playback.set_real_time(False)

    pipeline.start(config)
    try:
        if args.timestamps:
            write_timestamps(pipeline, playback, sys.stdout)
        else:
            display_depth(pipeline)
    finally:
        pipeline.stop()


if __name__ == "__main__":
    main()
