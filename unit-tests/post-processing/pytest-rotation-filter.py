# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import pyrealsense2 as rs
import numpy as np

# Parameters for frame creation and depth intrinsics
input_res_x = 640
input_res_y = 480
focal_length = 600
depth_units = 0.001
stereo_baseline_mm = 50
frames = 5  # Number of frames to process


# Function to create depth intrinsics directly
def create_depth_intrinsics():
    depth_intrinsics = rs.intrinsics()
    depth_intrinsics.width = input_res_x
    depth_intrinsics.height = input_res_y
    depth_intrinsics.ppx = input_res_x / 2.0
    depth_intrinsics.ppy = input_res_y / 2.0
    depth_intrinsics.fx = focal_length
    depth_intrinsics.fy = focal_length
    depth_intrinsics.model = rs.distortion.brown_conrady
    depth_intrinsics.coeffs = [0, 0, 0, 0, 0]
    return depth_intrinsics


# Function to create a video stream with specified parameters
def create_video_stream(depth_intrinsics):
    vs = rs.video_stream()
    vs.type = rs.stream.depth
    vs.index = 0
    vs.uid = 0
    vs.width = input_res_x
    vs.height = input_res_y
    vs.fps = 30
    vs.bpp = 2
    vs.fmt = rs.format.z16
    vs.intrinsics = depth_intrinsics
    return vs


# Function to create a synthetic frame
def create_frame(depth_stream_profile, index):
    frame = rs.software_video_frame()
    data = np.arange(input_res_x * input_res_y, dtype=np.uint16).reshape((input_res_y, input_res_x))
    frame.pixels = data.tobytes()
    frame.bpp = 2
    frame.stride = input_res_x * 2
    frame.timestamp = index * 33
    frame.domain = rs.timestamp_domain.system_time
    frame.frame_number = index
    frame.profile = depth_stream_profile.as_video_stream_profile()
    frame.depth_units = depth_units
    return frame


# Function to validate rotated results based on the angle
def validate_rotation_results(filtered_frame, angle):
    rotated_height = filtered_frame.profile.as_video_stream_profile().height()
    rotated_width = filtered_frame.profile.as_video_stream_profile().width()

    # Reshape the rotated data according to its actual dimensions
    rotated_data = np.frombuffer(filtered_frame.get_data(), dtype=np.uint16).reshape((rotated_height, rotated_width))

    # Original data for comparison
    original_data = np.arange(input_res_x * input_res_y, dtype=np.uint16).reshape((input_res_y, input_res_x))

    # Determine the expected rotated result based on the angle
    if angle == 90:
        expected_data = np.rot90(original_data, k=-1)  # Clockwise
    elif angle == 180:
        expected_data = np.rot90(original_data, k=2)  # 180 degrees
    elif angle == -90:
        expected_data = np.rot90(original_data, k=1)  # Counterclockwise

    # Convert numpy arrays to lists before comparison
    rotated_list = rotated_data.flatten().tolist()
    expected_list = expected_data.flatten().tolist()

    # Compare the flattened lists
    assert rotated_list == expected_list


################################################################################################
def test_rotation_filter():
    # Set up software device and depth sensor
    sw_dev = rs.software_device()
    depth_sensor = sw_dev.add_sensor("Depth")

    # Initialize intrinsics and video stream profile
    depth_intrinsics = create_depth_intrinsics()
    vs = create_video_stream(depth_intrinsics)
    depth_stream_profile = depth_sensor.add_video_stream(vs)

    frame_queue = rs.frame_queue(15)

    # Define rotation angles to test
    rotation_angles = [90, 180, -90]
    for angle in rotation_angles:
        rotation_filter = rs.rotation_filter([rs.stream.depth])
        rotation_filter.set_option(rs.option.rotation, angle)

        # Start depth sensor
        depth_sensor.open(depth_stream_profile)
        depth_sensor.start(frame_queue)

        for i in range(frames):
            # Create and process each frame
            frame = create_frame(depth_stream_profile, i)
            depth_sensor.on_video_frame(frame)

            # Wait for frames and apply rotation filter
            depth_frame = frame_queue.wait_for_frame()
            filtered_depth = rotation_filter.process(depth_frame)

            # Validate rotated frame results
            validate_rotation_results(filtered_depth, angle)

        # Stop and close the sensor after each angle test
        depth_sensor.stop()
        depth_sensor.close()


################################################################################################
def test_rotation_filter_yuyv_180():
    w, h = 8, 2
    y = (np.arange(w * h, dtype=np.uint8).reshape(h, w) + 10).astype(np.uint8)
    u = np.empty((h, w), dtype=np.uint8)
    v = np.empty((h, w), dtype=np.uint8)
    raw = bytearray()
    for row in range(h):
        for x in range(0, w, 2):
            u_val = 100 + row * 10 + x
            v_val = 150 + row * 10 + x
            u[row, x:x + 2] = u_val
            v[row, x:x + 2] = v_val
            raw.extend([int(y[row, x]), u_val, int(y[row, x + 1]), v_val])

    def encode(y_plane, u_plane, v_plane):
        out = bytearray()
        for row in range(h):
            for x in range(0, w, 2):
                out.extend([int(y_plane[row, x]), int(u_plane[row, x]),
                            int(y_plane[row, x + 1]), int(v_plane[row, x])])
        return bytes(out)

    expected = encode(np.rot90(y, 2), np.rot90(u, 2), np.rot90(v, 2))

    intr = rs.intrinsics()
    intr.width, intr.height = w, h
    intr.ppx, intr.ppy = w / 2, h / 2
    intr.fx, intr.fy = 4.0, 4.0
    intr.model = rs.distortion.none
    intr.coeffs = [0, 0, 0, 0, 0]

    dev = rs.software_device()
    sensor = dev.add_sensor("Color")
    vs = rs.video_stream()
    vs.type, vs.index, vs.uid = rs.stream.color, 0, 0
    vs.width, vs.height, vs.fps = w, h, 30
    vs.bpp, vs.fmt, vs.intrinsics = 2, rs.format.yuyv, intr
    profile = sensor.add_video_stream(vs).as_video_stream_profile()

    queue = rs.frame_queue(4)
    sensor.open(profile)
    sensor.start(queue)
    try:
        frame = rs.software_video_frame()
        frame.pixels = bytes(raw)
        frame.bpp = 2
        frame.stride = w * 2
        frame.timestamp = 1.0
        frame.domain = rs.timestamp_domain.hardware_clock
        frame.frame_number = 1
        frame.profile = profile
        sensor.on_video_frame(frame)
        source = queue.wait_for_frame()
        rotation = rs.rotation_filter([rs.stream.color])
        rotation.set_option(rs.option.rotation, 180)
        result = rotation.process(source)
        actual = np.frombuffer(bytes(result.get_data()), dtype=np.uint8).tobytes()
    finally:
        sensor.stop()
        sensor.close()

    assert actual == expected


def test_rotation_filter_color_90_deg_disabled():
    width, height = 8, 2
    y_plane = (np.arange(width * height, dtype=np.uint8).reshape(height, width) + 10).astype(np.uint8)
    u_plane = np.empty((height, width), dtype=np.uint8)
    v_plane = np.empty((height, width), dtype=np.uint8)
    for y in range(height):
        for x in range(0, width, 2):
            u_plane[y, x:x + 2] = 100 + y * 10 + x
            v_plane[y, x:x + 2] = 150 + y * 10 + x

    def encode_yuyv():
        raw = bytearray()
        for y in range(height):
            for x in range(0, width, 2):
                raw.extend([int(y_plane[y, x]), int(u_plane[y, x]),
                            int(y_plane[y, x + 1]), int(v_plane[y, x])])
        return bytes(raw)

    def encode_uyvy():
        raw = bytearray()
        for y in range(height):
            for x in range(0, width, 2):
                raw.extend([int(u_plane[y, x]), int(y_plane[y, x]),
                            int(v_plane[y, x]), int(y_plane[y, x + 1])])
        return bytes(raw)

    cases = [
        (rs.format.yuyv, encode_yuyv()),
        (rs.format.uyvy, encode_uyvy()),
    ]
    for fmt, pixels in cases:
        for angle in (90, -90):
            intr = rs.intrinsics()
            intr.width, intr.height = width, height
            intr.ppx, intr.ppy = width / 2, height / 2
            intr.fx, intr.fy = 4.0, 4.0
            intr.model = rs.distortion.none
            intr.coeffs = [0, 0, 0, 0, 0]

            dev = rs.software_device()
            sensor = dev.add_sensor("Color")
            vs = rs.video_stream()
            vs.type, vs.index, vs.uid = rs.stream.color, 0, 0
            vs.width, vs.height, vs.fps = width, height, 30
            vs.bpp, vs.fmt, vs.intrinsics = 2, fmt, intr
            profile = sensor.add_video_stream(vs).as_video_stream_profile()

            queue = rs.frame_queue(4)
            sensor.open(profile)
            sensor.start(queue)
            try:
                frame = rs.software_video_frame()
                frame.pixels = pixels
                frame.bpp = 2
                frame.stride = width * 2
                frame.timestamp = 1.0
                frame.domain = rs.timestamp_domain.hardware_clock
                frame.frame_number = 1
                frame.profile = profile
                sensor.on_video_frame(frame)
                source = queue.wait_for_frame()
                rotation = rs.rotation_filter([rs.stream.color])
                rotation.set_option(rs.option.rotation, angle)
                output = rotation.process(source)
                output_profile = output.get_profile().as_video_stream_profile()
                assert (output_profile.width(), output_profile.height()) == (width, height)
                assert bytes(output.get_data()) == pixels
            finally:
                sensor.stop()
                sensor.close()
