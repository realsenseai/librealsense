# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import pathlib
import platform
import re
import time

import pytest
import pyrealsense2 as rs
from pytest_check import check
import logging
log = logging.getLogger(__name__)

pytestmark = [
    pytest.mark.device_each("D400*"),
    pytest.mark.device_each("D585"),
    pytest.mark.device_exclude("D585S"),
    pytest.mark.extras_type_exclude("GMSL"),   # the USB dual RGB and GMSL dedicated sensor runs cover it
    pytest.mark.requires(fw={"D400*": "5.17.6.10", "D585": "7.63.59017"},
                         sensor="Motion Module"),   # health reports are on the IMU interface
    pytest.mark.known_issue("RSDEV-17308", device="D400*", fw_below="5.17.7.4", device_type="GMSL",
                            reason="IMU and health packets that are sent close to each other are lost"),
]

PERIOD_MS = 200
FIRST_REPORT_TIMEOUT = 5  # sec
TEMPERATURE_TOLERANCE = 5  # deg C, between a report and the option, read at different times


class report_collector:
    def __init__(self):
        self.reports = []

    def __call__(self, report):
        self.reports.append({"arrival": time.monotonic(), "channel": report.get_channel(), "timestamp": report.get_timestamp(),
                             "lost": report.get_lost_reports(), "sequence": report.get_sequence_number(),
                             "report_time": report.get_report_time(), "data": report.get_data(), "soc": report.get_temperature(rs.health_temperature.soc),
                             "size": len(report.get_data())})

    def wait_for(self, count, timeout):
        deadline = time.monotonic() + timeout
        while len(self.reports) < count and time.monotonic() < deadline:
            time.sleep(0.02)
        return len(self.reports) >= count


def default_depth_profile(depth_sensor):
    return next(p for p in depth_sensor.get_stream_profiles() if p.is_default() and p.stream_type() == rs.stream.depth)


def kernel_hides_hidraw(dev):
    """Before Linux 6.6 the sensor hub driver takes the IMU interface without a hidraw node, unless it is patched"""
    if platform.system() != "Linux" or tuple(int(n) for n in re.findall(r"\d+", platform.release())[:2]) >= (6, 6):
        return False
    camera_id = re.compile(rf"^HID_ID=\w+:0000(8086|38E5):0000{dev.get_info(rs.camera_info.product_id)}$", re.MULTILINE | re.IGNORECASE)
    return not any(camera_id.search(uevent.read_text()) for uevent in pathlib.Path("/sys/class/hidraw").glob("*/device/uevent"))


@pytest.fixture
def health(test_device):
    dev, _ = test_device
    monitor = rs.health_monitor(dev)
    if not monitor:
        if dev.get_info(rs.camera_info.connection_type) == "USB" and kernel_hides_hidraw(dev):
            pytest.skip(f"kernel {platform.release()} gives no hidraw node for the IMU interface")
        pytest.fail("no health monitor: the SDK did not find it, or the host gives no access to it (udev rules, GMSL driver)")
    collector = report_collector()
    monitor.set_callback(collector)
    try:
        yield monitor, collector
    finally:
        for channel in (rs.health_channel.errors, rs.health_channel.logs, rs.health_channel.temperatures):
            monitor.stop(channel)
        monitor.set_callback(lambda report: None)


def start_temperatures(monitor, collector):
    try:
        monitor.start(rs.health_channel.temperatures, PERIOD_MS)
    except RuntimeError as e:
        if "IMU lines are too short" in str(e):
            pytest.skip(f"GMSL tunnel mode: {e}")
        raise
    assert collector.wait_for(1, FIRST_REPORT_TIMEOUT), "no temperature report"


def check_reports(collector, seconds, pause=0):
    """The reports of the next `seconds` are on time, except for a `pause` of the camera, in order and complete"""
    first = len(collector.reports)
    time.sleep(seconds)
    reports = collector.reports[first:]
    log.info("%d temperature reports in %s sec, the last: %s", len(reports), seconds, reports[-1:])
    check.between(len(reports), 0.8 * (seconds - pause) * 1000 / PERIOD_MS, 1.2 * seconds * 1000 / PERIOD_MS + 1)
    stamps = [r["timestamp"] for r in reports]
    check.is_true(all(a < b for a, b in zip(stamps, stamps[1:])), "timestamps increase")
    check.equal(sum(r["lost"] for r in reports), 0, "lost reports")
    check.is_true(all((a["sequence"] + 1) % 256 == b["sequence"] for a, b in zip(reports, reports[1:])), "sequence numbers follow")
    for r in reports:
        check.equal(r["sequence"], r["data"][4])
        check.equal(r["report_time"], int.from_bytes(r["data"][10:14], "little"))
        check.equal(round(r["timestamp"] * 1000) % 2**32, r["report_time"], "the timestamp is the report time, extended")


def test_temperatures(test_device, health):
    dev, _ = test_device
    monitor, collector = health
    start_temperatures(monitor, collector)
    monitor.start(rs.health_channel.errors, PERIOD_MS)
    check_reports(collector, 3)   # longer than it takes a channel without reports to become silent
    check.equal(monitor.get_state(rs.health_channel.temperatures), rs.health_channel_state.active)
    # A healthy camera sends empty errors reports: they keep the channel active, and don't reach the callback
    check.equal(monitor.get_state(rs.health_channel.errors), rs.health_channel_state.active)
    monitor.stop(rs.health_channel.errors)

    report = collector.reports[-1]
    check.equal(report["channel"], rs.health_channel.temperatures)
    check.equal(report["size"], 256)
    assert report["soc"] is not None, "no SoC temperature"
    depth_sensor = dev.first_depth_sensor()
    if depth_sensor.supports(rs.option.soc_pvt_temperature):
        check.almost_equal(report["soc"], depth_sensor.get_option(rs.option.soc_pvt_temperature), abs=TEMPERATURE_TOLERANCE)
    elif depth_sensor.supports(rs.option.asic_temperature):   # D400, readable only while streaming
        depth_sensor.open(default_depth_profile(depth_sensor))
        depth_sensor.start(lambda frame: None)
        try:
            time.sleep(1)
            check.almost_equal(collector.reports[-1]["soc"], depth_sensor.get_option(rs.option.asic_temperature), abs=TEMPERATURE_TOLERANCE)
        finally:
            depth_sensor.stop()
            depth_sensor.close()

    monitor.stop(rs.health_channel.temperatures)
    count = len(collector.reports)
    time.sleep(3 * PERIOD_MS / 1000)
    check.equal(len(collector.reports), count, "no report after stop()")
    check.equal(monitor.get_state(rs.health_channel.temperatures), rs.health_channel_state.off)


def test_period(health):
    monitor, collector = health
    start_temperatures(monitor, collector)
    for bad_period in (0, 50, 150, 3600100):
        with pytest.raises(RuntimeError):
            monitor.start(rs.health_channel.temperatures, bad_period)
    with pytest.raises(ValueError):
        monitor.set_callback(None)
    check_reports(collector, 2)   # what was refused changes nothing

    monitor.start(rs.health_channel.temperatures, 500)
    time.sleep(0.5)   # reports of the old period that are on their way
    first = len(collector.reports)
    time.sleep(2)
    check.between(len(collector.reports) - first, 2, 6)


def test_next_to_motion(test_device, health):
    """Over GMSL the IMU and the health reports share a video node; both arrive, whichever starts first"""
    dev, _ = test_device
    monitor, collector = health
    motion_sensor = next((s for s in dev.query_sensors() if s.is_motion_sensor()), None)
    if not motion_sensor:
        pytest.skip("no motion sensor")
    is_d400 = dev.get_info(rs.camera_info.product_line) == "D400"
    min_fps = 100 if is_d400 and dev.get_info(rs.camera_info.connection_type) == "GMSL" else 0   # it sends 100 Hz when asked for 50
    gyro = min((p for p in motion_sensor.get_stream_profiles() if p.stream_type() == rs.stream.gyro and p.fps() >= min_fps),
               key=lambda p: p.fps())
    motion_times = []
    # D400 FW holds the reports back for up to 0.8 sec around a start or stop of the IMU
    pause = 1 if is_d400 else 0

    start_temperatures(monitor, collector)
    motion_sensor.open(gyro)
    try:
        motion_sensor.start(lambda frame: motion_times.append(time.monotonic()))
        try:
            time.sleep(1)   # the first frames, and a restart of the shared node
            check_reports(collector, 2, pause)
            recent = [t for t in motion_times if t > time.monotonic() - 2]
            check.between(len(recent) / 2, 0.8 * gyro.fps(), 1.2 * gyro.fps(), "gyro rate with health on")

            monitor.stop(rs.health_channel.temperatures)
            collector.reports.clear()
            start_temperatures(monitor, collector)   # now with the IMU first
            check_reports(collector, 1.6, pause)
            check.greater(motion_times[-1], time.monotonic() - 0.5, "gyro still arrives")
        finally:
            motion_sensor.stop()
    finally:
        motion_sensor.close()
    time.sleep(1)
    check_reports(collector, 1.6, pause)   # health goes on after the IMU stops


def test_record_and_playback(test_device, health, tmp_path):
    dev, ctx = test_device
    monitor, collector = health
    filename = str(tmp_path / "health.db3")
    depth_sensor = dev.first_depth_sensor()
    profile = default_depth_profile(depth_sensor)

    start_temperatures(monitor, collector)
    recorder = rs.recorder(filename, dev)
    first = len(collector.reports)
    recorded_sensor = recorder.first_depth_sensor()
    recorded_sensor.open(profile)
    recorded_sensor.start(lambda frame: None)
    time.sleep(3)
    recorded_sensor.stop()
    recorded_sensor.close()
    monitor.stop(rs.health_channel.temperatures)
    del recorded_sensor, recorder   # closes the file
    recorded = [{k: v for k, v in r.items() if k != "arrival"} for r in collector.reports[first:]]
    assert len(recorded) >= 10

    playback = rs.playback(ctx.load_device(filename))
    playback.set_real_time(False)
    statuses = []
    playback.set_status_changed_callback(statuses.append)
    played_monitor = rs.health_monitor(playback)
    assert played_monitor, "no health monitor in the file"
    played = report_collector()
    played_monitor.set_callback(played)
    played_monitor.start(rs.health_channel.temperatures)
    sensor = playback.query_sensors()[0]
    sensor.open(sensor.get_stream_profiles()[0])
    sensor.start(lambda frame: None)
    # A report on its way while the recorder was created may be in the file and not in `recorded`: wait for the end
    deadline = time.monotonic() + 10
    while rs.playback_status.stopped not in statuses and time.monotonic() < deadline:
        time.sleep(0.02)
    sensor.stop()
    sensor.close()
    played_reports = [{k: v for k, v in r.items() if k != "arrival"} for r in played.reports]
    check.is_true(played_reports[-len(recorded):] == recorded, "the same reports, byte for byte")
    check.less_equal(len(played_reports), len(recorded) + 1)
