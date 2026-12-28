# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import time

import pytest
import pyrealsense2 as rs
from pytest_check import check
import logging
log = logging.getLogger(__name__)

pytestmark = [pytest.mark.device_each("D500*")]

ERRORS = rs.health_channel.errors
TEMPERATURES = rs.health_channel.temperatures
PERIOD_OPTION = {ERRORS: rs.option.health_errors_period, TEMPERATURES: rs.option.health_temperatures_period}

PERIOD_MS = 200
FIRST_REPORT_TIMEOUT = 5  # sec
TEMPERATURE_TOLERANCE = 5  # deg C, between a report and the option, read at different times


def wait_until(condition, timeout):
    deadline = time.monotonic() + timeout
    while not condition() and time.monotonic() < deadline:
        time.sleep(0.02)
    return condition()


class report_collector:
    def __init__(self):
        self.reports = []

    def __call__(self, frame):
        report = frame.as_health_frame()
        self.reports.append({"channel": report.get_channel(), "timestamp": report.get_timestamp(),
                             "number": report.get_frame_number(),
                             "counter": report.get_frame_metadata(rs.frame_metadata_value.frame_counter),
                             "time_us": report.get_frame_metadata(rs.frame_metadata_value.frame_timestamp),
                             "lost": report.get_frame_metadata(rs.frame_metadata_value.health_lost_reports),
                             "soc": report.get_temperature(rs.health_temperature.soc),
                             "data": bytes(report.get_data())})

    def of(self, channel):
        return [r for r in list(self.reports) if r["channel"] == channel]


def find_health(dev):
    return next((s.as_health_sensor() for s in dev.query_sensors() if s.is_health_sensor()), None)


@pytest.fixture
def health(test_device):
    dev, _ = test_device
    sensor = find_health(dev)
    if not sensor:
        pytest.skip("no health sensor: not in this camera or its FW, or the host gives no access to it")
    defaults = {o: sensor.get_option(o) for o in PERIOD_OPTION.values()}
    yield sensor, report_collector()
    if sensor.get_active_streams():
        sensor.stop()
        sensor.close()
    for option, value in defaults.items():
        sensor.set_option(option, value)


def start(sensor, collector, channel=TEMPERATURES):
    sensor.set_option(PERIOD_OPTION[channel], PERIOD_MS)
    is_first = not sensor.get_active_streams()
    sensor.open(sensor.get_profile(channel))
    if is_first:
        try:
            sensor.start(collector)
        except RuntimeError as e:
            sensor.close()
            if "IMU lines are too short" in str(e):
                pytest.skip(f"GMSL tunnel mode: {e}")
            raise
    assert wait_until(lambda: collector.of(channel), FIRST_REPORT_TIMEOUT), f"no {channel} report"


def check_reports(collector, seconds, channel=TEMPERATURES):
    """The reports of the next `seconds` are on time, in order and complete"""
    first = len(collector.of(channel))
    time.sleep(seconds)
    reports = collector.of(channel)[first:]
    log.info("%d %s reports in %s sec, the last: %s", len(reports), channel, seconds, reports[-1:])
    check.between(len(reports), 0.8 * seconds * 1000 / PERIOD_MS, 1.2 * seconds * 1000 / PERIOD_MS + 1)
    stamps = [r["timestamp"] for r in reports]
    check.is_true(all(a < b for a, b in zip(stamps, stamps[1:])), "timestamps increase")
    check.equal(sum(r["lost"] for r in reports), 0, "lost reports")


def test_temperatures(test_device, health):
    dev, _ = test_device
    sensor, collector = health
    start(sensor, collector)
    check_reports(collector, 3)

    report = collector.reports[-1]
    check.equal(len(report["data"]), 256)
    assert report["soc"] is not None, "no SoC temperature"
    depth_sensor = dev.first_depth_sensor()
    if depth_sensor.supports(rs.option.soc_pvt_temperature):
        check.almost_equal(report["soc"], depth_sensor.get_option(rs.option.soc_pvt_temperature), abs=TEMPERATURE_TOLERANCE)

    # The camera's own numbers are the metadata; the frame has them without the wraps
    for r in collector.reports:
        check.equal(r["counter"], r["number"] % 256)
        check.almost_equal(r["time_us"], round(r["timestamp"] * 1000) % 2**32, abs=1)

    sensor.stop()
    count = len(collector.reports)
    time.sleep(3 * PERIOD_MS / 1000)
    check.equal(len(collector.reports), count, "no report after stop()")
    sensor.close()


def test_period(health):
    sensor, collector = health
    start(sensor, collector)
    for bad_period in (0, 50, 150, 3600100):
        with pytest.raises(RuntimeError):
            sensor.set_option(rs.option.health_temperatures_period, bad_period)
    check_reports(collector, 2)   # a refused period changes nothing

    sensor.set_option(rs.option.health_temperatures_period, 1000)
    time.sleep(0.5)   # reports of the old period that are on their way
    first = len(collector.reports)
    time.sleep(4)
    check.between(len(collector.reports) - first, 3, 5)


def test_channels_on_their_own(health):
    """Errors open and close while temperatures run. A healthy camera sends empty error reports"""
    sensor, collector = health
    start(sensor, collector)
    start(sensor, collector, ERRORS)
    check_reports(collector, 2, ERRORS)

    sensor.close([sensor.get_profile(ERRORS)])
    time.sleep(0.5)
    count = len(collector.of(ERRORS))
    check_reports(collector, 2)
    check.equal(len(collector.of(ERRORS)), count, "no error report after close()")


def test_next_to_motion(test_device, health):
    """Over GMSL the IMU and the health reports share a video node; both arrive, whichever starts first"""
    dev, _ = test_device
    sensor, collector = health
    motion_sensor = next((s for s in dev.query_sensors() if s.is_motion_sensor()), None)
    if not motion_sensor:
        pytest.skip("no motion sensor")
    gyro = min((p for p in motion_sensor.get_stream_profiles() if p.stream_type() == rs.stream.gyro), key=lambda p: p.fps())
    motion_times = []

    start(sensor, collector)
    motion_sensor.open(gyro)
    try:
        motion_sensor.start(lambda frame: motion_times.append(time.monotonic()))
        try:
            time.sleep(1)   # the first frames, and a restart of the shared node
            check_reports(collector, 3)
            recent = [t for t in motion_times if t > time.monotonic() - 2]
            check.between(len(recent) / 2, 0.8 * gyro.fps(), 1.2 * gyro.fps(), "gyro rate with health on")

            sensor.stop()
            sensor.close()
            collector.reports.clear()
            start(sensor, collector)   # now with the IMU first
            check_reports(collector, 2)
            check.greater(motion_times[-1], time.monotonic() - 0.5, "gyro still arrives")
        finally:
            motion_sensor.stop()
    finally:
        motion_sensor.close()
    time.sleep(1)
    check_reports(collector, 2)   # health goes on after the IMU stops


def test_record_playback(test_device, health, tmp_path):
    """The file gives back the same reports, bytes and metadata"""
    dev, _ = test_device
    file_name = str(tmp_path / "health.db3")
    recorder = rs.recorder(file_name, dev)
    sensor, collector = find_health(recorder), report_collector()
    start(sensor, collector)
    start(sensor, collector, ERRORS)
    time.sleep(2)
    sensor.stop()
    sensor.close()
    del sensor, recorder   # writes the file

    playback = rs.context().load_device(file_name)
    playback.set_real_time(False)
    sensor, played = find_health(playback), report_collector()
    assert sensor, "no health sensor in the file"
    sensor.open(sensor.get_stream_profiles())
    sensor.start(played)
    wait_until(lambda: len(played.reports) >= len(collector.reports), 5)
    sensor.stop()
    sensor.close()
    for channel in (ERRORS, TEMPERATURES):
        expected, got = collector.of(channel), played.of(channel)
        check.equal(len(got), len(expected))
        for a, b in zip(expected, got):
            check.almost_equal(a.pop("timestamp"), b.pop("timestamp"), abs=0.001)
            check.equal(b, a)


def test_pipeline(test_device, health):
    """Video keeps its rate next to a channel that rarely reports, and each report arrives once"""
    dev, ctx = test_device
    sensor, collector = health
    config = rs.config()
    config.enable_device(dev.get_info(rs.camera_info.serial_number))
    config.enable_stream(rs.stream.depth, rs.format.z16, 30)
    config.enable_stream(rs.stream.color, rs.format.rgb8, 30)
    config.enable_stream(rs.stream.health, int(TEMPERATURES), rs.format.health_report, 0)
    pipeline = rs.pipeline(ctx)
    pipeline.start(config)
    try:
        for _ in range(30):
            pipeline.wait_for_frames()
        color_numbers, start_time = [], time.monotonic()
        while time.monotonic() - start_time < 5:
            frames = pipeline.wait_for_frames()
            for frame in frames:
                if frame.is_health_frame():
                    collector(frame)
                elif frame.get_profile().stream_type() == rs.stream.color:
                    color_numbers.append(frame.get_frame_number())   # a frameset may repeat or skip one
    finally:
        pipeline.stop()
    check.between((color_numbers[-1] - color_numbers[0]) / 5, 27, 33)
    numbers = [r["number"] for r in collector.reports]
    check.between(len(numbers), 3, 7)   # the default period is 1 sec
    check.equal(numbers, list(range(numbers[0], numbers[0] + len(numbers))) if numbers else None)
