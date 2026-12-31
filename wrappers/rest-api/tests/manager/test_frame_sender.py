# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import asyncio
import json
import struct

import pyrealsense2 as rs

from app.services.frame_sender import FrameSender, encode_frame


class _Intrinsics:
    width, height, ppx, ppy, fx, fy = 2, 2, 1.0, 1.0, 2.5, 2.5
    model, coeffs = rs.distortion.brown_conrady, [0.0] * 5


class _Profile:
    def stream_type(self): return rs.stream.depth
    def stream_index(self): return 0
    def format(self): return rs.format.z16
    def fps(self): return 30
    def as_video_stream_profile(self): return self
    def get_intrinsics(self): return _Intrinsics()


class _Frame:
    """A 2x2 Z16 depth frame reporting one metadata value."""

    def __init__(self, number, data=b"\x01\x00\x02\x00\x03\x00\x04\x00"):
        self.number, self.data = number, data

    def get_profile(self): return _Profile()
    def get_frame_number(self): return self.number
    def get_timestamp(self): return 1000.5
    def get_frame_timestamp_domain(self): return rs.timestamp_domain.hardware_clock
    def supports_frame_metadata(self, md): return md == rs.frame_metadata_value.actual_exposure
    def get_frame_metadata(self, md): return 33
    def is_video_frame(self): return True
    def as_video_frame(self): return self
    def is_depth_frame(self): return True
    def as_depth_frame(self): return self
    def is_labeled_points(self): return False
    def is_object_detection_frame(self): return False
    def get_units(self): return 0.001
    def get_width(self): return 2
    def get_height(self): return 2
    def get_stride_in_bytes(self): return 4
    def get_bytes_per_pixel(self): return 2
    def get_data(self): return self.data


def _decode(message):
    (length,) = struct.unpack_from("<I", message)
    return json.loads(message[4:4 + length]), message[4 + length:]


class _WebSocket:
    def __init__(self):
        self.sent = []
        self.closed = asyncio.Event()
        self.close_code = None

    async def send_bytes(self, message):
        self.sent.append(message)

    async def close(self, code, reason):
        self.close_code = code
        self.closed.set()  # the client answers the close

    async def receive(self):
        await self.closed.wait()
        return {"type": "websocket.disconnect"}


class _Colorizer:
    def get_color_table(self, depth):
        return b""


def test_message_is_header_then_unchanged_bytes():
    header, data = _decode(encode_frame(_Frame(7)))
    assert data == _Frame(7).data
    assert header == {
        "frame_number": 7, "timestamp": 1000.5, "timestamp_domain": "hardware_clock",
        "stream_type": "depth", "stream_index": 0, "format": "z16", "fps": 30,
        "metadata": {"actual_exposure": 33}, "width": 2, "height": 2, "stride": 4, "bpp": 2,
        "intrinsics": {"width": 2, "height": 2, "ppx": 1.0, "ppy": 1.0, "fx": 2.5, "fy": 2.5,
                       "model": "brown_conrady", "coeffs": [0.0] * 5},
        "units": 0.001,
    }


def test_color_table_follows_the_frame_bytes():
    header, data = _decode(encode_frame(_Frame(7), b"\x05" * 6))
    assert header["color_table_size"] == 6
    assert data == _Frame(7).data + b"\x05" * 6


class _LabeledPoints(_Frame):
    """A labeled cloud of 2 points, behind a header in its raw bytes"""

    def __init__(self):
        super().__init__(7, b"MAP1" + b"\x00" * 40)
    def is_depth_frame(self): return False
    def is_labeled_points(self): return True
    def as_labeled_points(self): return self
    def get_width(self): return 2
    def get_height(self): return 1
    def get_vertices(self): return struct.pack("<6f", 1, 2, 3, 4, 5, 6)
    def get_labels(self): return b"\x03\x04"


class _Detection:
    class_id, score, top_left_x, top_left_y, bottom_right_x, bottom_right_y, depth = 1, 90, 2, 3, 40, 50, 1.5
    world_position = rs.vector()
    center_of_mass_x, center_of_mass_y, center_of_mass_valid = 0.0, 0.0, 0


class _Detections(_Frame):
    def is_object_detection_frame(self): return True
    def as_object_detection_frame(self): return self
    def get_detection_count(self): return 1
    def get_detection(self, i): return _Detection()


def test_a_labeled_cloud_is_sent_as_the_sdk_reads_it():
    header, data = _decode(encode_frame(_LabeledPoints()))
    assert (header["width"], header["height"]) == (2, 1)
    assert data == struct.pack("<6f", 1, 2, 3, 4, 5, 6) + b"\x03\x04"


def test_detections_are_in_the_header_instead_of_the_bytes():
    header, data = _decode(encode_frame(_Detections(7)))
    assert data == b""
    assert header["detections"] == [{
        "class_id": 1, "score": 90, "top_left_x": 2, "top_left_y": 3, "bottom_right_x": 40, "bottom_right_y": 50,
        "depth": 1.5, "world_position": [0.0, 0.0, 0.0], "center_of_mass_x": 0.0, "center_of_mass_y": 0.0,
        "center_of_mass_valid": 0}]


def test_a_frame_the_sdk_cant_read_is_not_sent():
    class _Unreadable(_LabeledPoints):
        def get_vertices(self): raise RuntimeError("unknown size")
    FrameSender().send("dev", _Unreadable(), _Colorizer())  # no message, and no error on the SDK's thread


def test_only_subscribers_of_the_stream_get_frames_and_a_slow_one_gets_the_newest():
    async def scenario():
        sender = FrameSender()
        depth, color = _WebSocket(), _WebSocket()
        serving = [asyncio.ensure_future(sender.serve(depth, "dev", rs.stream.depth, 0)),
                   asyncio.ensure_future(sender.serve(color, "dev", rs.stream.color, 0))]
        await asyncio.sleep(0)

        for number in (1, 2, 3):  # arrive before the sender gets to run: only the newest is sent
            sender.send("dev", _Frame(number), _Colorizer())
        await asyncio.sleep(0.01)
        sender.send("dev", _Frame(4), _Colorizer())
        await asyncio.sleep(0.01)

        depth.closed.set()
        color.closed.set()
        await asyncio.gather(*serving)
        sender.send("dev", _Frame(5), _Colorizer())  # nobody subscribed any more
        return depth.sent, color.sent, sender

    depth_sent, color_sent, sender = asyncio.run(scenario())
    assert [_decode(m)[0]["frame_number"] for m in depth_sent] == [3, 4]
    assert color_sent == []
    assert sender._subscribers == {}


def test_the_server_never_closes_a_socket():
    """A socket opened before its stream runs, or kept across a stop, just gets the frames whenever there are any"""
    async def scenario():
        sender, socket = FrameSender(), _WebSocket()
        serving = asyncio.ensure_future(sender.serve(socket, "dev", rs.stream.depth, 0))
        await asyncio.sleep(0.01)  # nothing streams yet: the socket waits
        sender.send("dev", _Frame(1), _Colorizer())
        await asyncio.sleep(0.01)
        socket.closed.set()  # the client closes it
        await serving
        return socket.close_code, [_decode(m)[0]["frame_number"] for m in socket.sent], sender._subscribers

    assert asyncio.run(scenario()) == (None, [1], {})
