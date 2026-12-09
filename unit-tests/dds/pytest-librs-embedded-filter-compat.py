# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import pytest
from rspy import test
import rspy.log

pytestmark = [pytest.mark.dds]
DOMAIN = 123  # Isolate the mock from physical cameras on the configured domain.

LEGACY_OPTIONS = [
    ["Enable", 0, 0, 1, 1, 0, "Enable ICR", ["int"]],
    ["Secondary frame downscale ratio", "2", ["1", "2", "4"], "2", "Ratio"],
    ["Secondary frame disparity shift", 0, 0, 256, 1, 0, "Shift", ["int"]],
    ["Threshold", 550, 0, 10000, 1, 550, "Threshold", ["int"]],
]
CURRENT_OPTIONS = [
    ["Mode", 0, 0, 2, 1, 0, "ICR mode", ["int"]],
    ["Downscale Ratio", 1, 1, 2, 1, 1, "Ratio", ["int"]],
    ["High-Res Mode", 0, 0, 2, 1, 0, "High-Res mode", ["int"]],
    ["High-Res Offset", 126, 0, 256, 1, 126, "Shift", ["int"]],
    ["Smoothing Offset", 0, 0, 10000, 1, 0, "Smoothing", ["int"]],
    ["Completion Offset", 0, 0, 10000, 1, 0, "Completion", ["int"]],
    ["Nominal MinZ", 0, 0, 500, 0, 0, "Nominal MinZ", ["int", "read-only"]],
    ["Improved MinZ", 0, 0, 500, 0, 0, "Improved MinZ", ["int", "read-only"]],
]

if rspy.log.nested is not None:
    import pyrealdds as dds

    participant = dds.participant()
    participant.init(DOMAIN, "filter-compat-server")

    def create_device(schema):
        global server
        info = dds.message.device_info.from_json({
            "name": "Filter compatibility device",
            "topic-root": "realdds/filter-compat/" + schema,
            "product-line": "D500",
        })
        depth = dds.depth_stream_server("Depth", "Stereo Module")
        depth.init_profiles([dds.video_stream_profile(30, dds.video_encoding.z16, 640, 480)], 0)
        depth.init_options([])
        depth.init_embedded_filters([
            dds.embedded_filter.from_json({
                "name": "Improved Close Range Depth",
                "options": LEGACY_OPTIONS if schema == "legacy" else CURRENT_OPTIONS,
            }),
            dds.embedded_filter.from_json({
                "name": "Decimation Filter",
                "options": [
                    ["Toggle", 0, 0, 1, 1, 0, "Enable", ["int"]],
                    ["Magnitude", 2, 1, 8, 1, 2, "Magnitude", ["int"]],
                ],
            }),
        ])
        color = dds.color_stream_server("Color", "RGB Camera")
        color.init_profiles([dds.video_stream_profile(30, dds.video_encoding.rgb, 640, 480)], 0)
        color.init_options([])
        od = dds.object_detection_stream_server("ObjectDetection", "Perception")
        od.init_profiles([dds.perception_stream_profile(30)], 0)
        od.init_options([dds.option.from_json(
            ["Detection Distance", 1, 0, 1, 1, 1, "Distance output", ["int"]])])
        server = dds.device_server(participant, info.topic_root)
        server.init([depth, color, od], [], {})
        server.on_control(lambda srv, id, control, reply: True)
        server.broadcast(info)

else:
    from rspy import librs as rs

    @pytest.fixture(scope="module", params=["legacy", "eight-field"])
    def device_and_schema(request):
        with test.remote.fork(script=__file__, nested_indent=None) as remote:
            remote.run(f"create_device({request.param!r})")
            context = rs.context({"dds": {
                "enabled": True, "domain": DOMAIN,
            }})
            device = rs.wait_for_devices(context, rs.only_sw_devices, n=1.)
            yield device, request.param
            del device, context

    def test_device_and_supported_filters_survive(device_and_schema):
        device, schema = device_and_schema
        sensors = {s.get_info(rs.camera_info.name): s for s in device.query_sensors()}
        assert set(sensors) == {"Stereo Module", "RGB Camera", "Perception"}
        for name, stream in (("Stereo Module", rs.stream.depth),
                             ("RGB Camera", rs.stream.color),
                             ("Perception", rs.stream.object_detection)):
            assert any(p.stream_type() == stream for p in sensors[name].get_stream_profiles())
        od = sensors["Perception"]
        assert od.supports(rs.option.detection_distance)
        od.set_option(rs.option.detection_distance, 0)
        assert od.get_option(rs.option.detection_distance) == 0

        # The supported filter follows ICR in discovery, so it also tests continuation after a failure.
        depth = sensors["Stereo Module"]
        decimation = depth.get_embedded_decimation_filter()
        assert decimation.get_option(rs.option.filter_magnitude) == 2
        if schema == "legacy":
            icr = depth.get_embedded_close_range_filter()
            assert set(icr.get_supported_options()) == {
                rs.option.embedded_filter_enabled, rs.option.downscale_ratio,
                rs.option.disparity_shift, rs.option.threshold,
            }
            assert icr.get_option(rs.option.embedded_filter_enabled) == 0
            assert icr.get_option(rs.option.threshold) == 550
        else:
            with pytest.raises(RuntimeError):
                depth.get_embedded_close_range_filter()
