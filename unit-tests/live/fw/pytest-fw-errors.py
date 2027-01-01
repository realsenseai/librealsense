# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import logging
import threading
import time

import pytest
import pyrealsense2 as rs
import pyrsutils as rsutils
from rspy.stopwatch import Stopwatch

log = logging.getLogger(__name__)

# This test monitors firmware error notifications during streaming to ensure hardware stability

pytestmark = [
    pytest.mark.device_each("D400*"),
    pytest.mark.device_each("D500*"),
    pytest.mark.device_exclude("D585 Dual RGB"),   # no firmware commands in dual RGB
    pytest.mark.device_exclude("D585 Proto Dual RGB"),
    pytest.mark.context("nightly"),
]

STREAMING_DURATION_SECONDS = 10  # Duration to stream and monitor for FW errors
ERROR_TOLERANCE = 0  # No firmware errors should be tolerated

OPCODE_TRIGGER_ERROR = 0x4D  # HWM opcode that injects a firmware error
ERROR_ID_REC_ERROR = 25      # one-time error class: latched once, never re-raised
NOTIFICATION_TIMEOUT_S = 5   # the handler polls every 1 s
SETTLE_AFTER_FIRST_S = 3     # an uncleared error would be re-reported on each poll

# known_issue for single errors: a D585 reporting only these is XFAIL, any other error fails
D585_KNOWN_ERRORS = {"IPU PS MEM NON FATAL ERROR", "SDP MEM NON FATAL ERROR", "IPU IS MEM NON FATAL ERROR"}
D585_GMSL_KNOWN_ERRORS = {"HOM MEM FATAL ERROR"}  # raised around each reset over GMSL

def get_known_errors(device, current_fw_version):
    """Known errors for this device and firmware version"""
    # D400 FW sometimes reports one MIPI error as Depth starts after power-on (frames keep flowing)
    known_errors = ["Left MIPI error", "Right MIPI error"]

    # Motion Module failure is a known issue starting before firmware 5.17.0.12
    if (rsutils.version(current_fw_version) < rsutils.version(5, 17, 0, 12)):
        known_errors.append("Motion Module failure")  # See also RSDSO-20645
        # Add other version-specific known errors here as needed

    name = device.get_info(rs.camera_info.name)
    if "D585" in name and "D585S" not in name and rsutils.version(current_fw_version) >= rsutils.version(7, 63, 59186, 0):
        known_errors.extend(D585_KNOWN_ERRORS)
        if device.get_info(rs.camera_info.connection_type) == "GMSL":
            known_errors.extend(D585_GMSL_KNOWN_ERRORS)

    return known_errors

def error_polling_expected(device):
    """D400 GMSL serves FW errors only from FW 5.17.6 with d4xx driver 1.0.7.6"""
    connection = device.get_info(rs.camera_info.connection_type)
    if connection == "DDS":
        return False
    if connection == "GMSL" and device.get_info(rs.camera_info.product_line) == "D400":
        if not device.supports(rs.camera_info.mipi_driver_version):
            return False
        fw = rsutils.version(device.get_info(rs.camera_info.firmware_version))
        driver = rsutils.version(device.get_info(rs.camera_info.mipi_driver_version))
        return fw >= rsutils.version(5, 17, 6, 0) and driver >= rsutils.version(1, 0, 7, 6)
    return True

class FirmwareErrorMonitor:
    def __init__(self, known_errors=None):
        self.firmware_errors = []
        self.hardware_errors = []
        self.known_errors = []
        self.known_error_list = known_errors or []
        self.lock = threading.Lock()

    def notification_callback(self, notification):
        """Callback to handle firmware notifications"""
        category = notification.get_category()
        severity = notification.get_severity()
        description = notification.get_description()
        timestamp = notification.get_timestamp()

        with self.lock:
            log.debug("Notification received - Category: %s, Severity: %s, Description: %s", category, severity, description)

            # Check if this is a known error that should be ignored
            is_known_error = any(known_error in description for known_error in self.known_error_list)

            if is_known_error:
                error_info = {
                    'category': category,
                    'severity': severity,
                    'description': description,
                    'timestamp': timestamp
                }
                self.known_errors.append(error_info)
                log.warning("Known error detected (ignored): %s", description)
                return  # Don't count as failure

            # Check for hardware errors (firmware errors typically fall under this category)
            if category == rs.notification_category.hardware_error:
                error_info = {
                    'category': category,
                    'severity': severity,
                    'description': description,
                    'timestamp': timestamp
                }
                self.hardware_errors.append(error_info)
                log.warning("Hardware error detected: %s", description)

            # Check for unknown errors which might include firmware issues
            elif category == rs.notification_category.unknown_error:
                error_info = {
                    'category': category,
                    'severity': severity,
                    'description': description,
                    'timestamp': timestamp
                }
                self.firmware_errors.append(error_info)
                log.warning("Unknown error detected: %s", description)

    def get_error_count(self):
        """Get total number of firmware-related errors (excluding known errors)"""
        with self.lock:
            return len(self.firmware_errors) + len(self.hardware_errors)

    def get_error_summary(self):
        """Get summary of all detected errors"""
        with self.lock:
            return {
                'firmware_errors': self.firmware_errors.copy(),
                'hardware_errors': self.hardware_errors.copy(),
                'known_errors': self.known_errors.copy(),
                'total_errors': len(self.firmware_errors) + len(self.hardware_errors)
            }


@pytest.mark.known_issue("RSDEV-18153", device="D585S", fw="8.63.58956",
                          reason="APM COMMUNICATION FAILURE every 1-2 s while streaming")
def test_firmware_error_monitoring(test_device):
    device, ctx = test_device

    # Get device info for logging
    device_name = device.get_info(rs.camera_info.name)
    device_serial = device.get_info(rs.camera_info.serial_number)
    firmware_version = device.get_info(rs.camera_info.firmware_version)

    log.info("Testing device: %s (S/N: %s, FW: %s)", device_name, device_serial, firmware_version)

    known_errors = get_known_errors(device, firmware_version)
    log.info("Known errors for %s FW %s: %s", device_name, firmware_version, ', '.join(known_errors))

    # Set up error monitor with the known errors for this device and FW
    error_monitor = FirmwareErrorMonitor(known_errors)

    # Query all available sensors and register notification callbacks
    sensors = device.query_sensors()
    registered_sensors = []

    for sensor in sensors:
        try:
            sensor_name = sensor.get_info(rs.camera_info.name)
            sensor.set_notifications_callback(error_monitor.notification_callback)
            registered_sensors.append(sensor_name)
            log.debug("Registered notification callback for %s", sensor_name)
        except Exception as e:
            sensor_name = "Unknown sensor"
            try:
                sensor_name = sensor.get_info(rs.camera_info.name)
            except Exception:
                pass
            log.warning("Could not register notification callback for %s: %s", sensor_name, e)

    log.info("Monitoring firmware errors on %d sensors: %s", len(registered_sensors), ', '.join(registered_sensors))

    # Without error polling the callbacks register fine but FW errors are never reported
    if error_polling_expected(device):
        assert any(s.supports(rs.option.error_polling_enabled) for s in sensors), "no sensor supports FW error polling"

    # Start streaming
    pipe = rs.pipeline(ctx)
    # On hubless multi-device rigs (e.g. Jetson with D457 + D436) the context sees every
    # connected device; without enable_device(sn) the pipeline picks the first match.
    cfg = rs.config()
    cfg.enable_device(device_serial)

    try:
        pipe.start(cfg)
        log.info("Started streaming, monitoring for firmware errors for %d seconds...", STREAMING_DURATION_SECONDS)

        stopwatch = Stopwatch()
        frame_count = 0
        last_log_time = 0

        # Stream for specified duration while monitoring for errors
        while stopwatch.get_elapsed() < STREAMING_DURATION_SECONDS:
            try:
                frames = pipe.wait_for_frames()

                # Verify we're getting frames
                if frames:
                    frame_count += 1
                    elapsed = stopwatch.get_elapsed()

                    # Log every second using stopwatch timing
                    if elapsed - last_log_time >= 1.0:
                        error_count = error_monitor.get_error_count()
                        log.debug("Streaming progress: %.1fs, %d frames, %d errors detected", elapsed, frame_count, error_count)
                        last_log_time = elapsed

            except RuntimeError as e:
                log.warning("Frame timeout or error during streaming: %s", e)
                # Continue monitoring even if individual frames fail

        elapsed_time = stopwatch.get_elapsed()
        log.info("Streaming completed - Duration: %.1fs, Total frames: %d", elapsed_time, frame_count)

    finally:
        pipe.stop()
        log.debug("Pipeline stopped")

    # Analyze results
    error_summary = error_monitor.get_error_summary()
    total_errors = error_summary['total_errors']

    log.info("Firmware error monitoring results:")
    log.info("  - Total errors detected: %d", total_errors)
    log.info("  - Hardware errors: %d", len(error_summary['hardware_errors']))
    log.info("  - Unknown/Firmware errors: %d", len(error_summary['firmware_errors']))
    log.info("  - Known errors (ignored): %d", len(error_summary['known_errors']))

    # Log detailed error information if any errors were found
    if total_errors > 0:
        log.warning("Detailed error information:")

        for i, error in enumerate(error_summary['hardware_errors']):
            log.warning("  Hardware Error %d: %s (Severity: %s)", i + 1, error['description'], error['severity'])

        for i, error in enumerate(error_summary['firmware_errors']):
            log.warning("  Firmware Error %d: %s (Severity: %s)", i + 1, error['description'], error['severity'])

    # Log known errors for informational purposes
    if len(error_summary['known_errors']) > 0:
        log.info("Known errors detected (ignored for test result):")
        for i, error in enumerate(error_summary['known_errors']):
            log.info("  Known Error %d: %s (Severity: %s)", i + 1, error['description'], error['severity'])

    # Test assertion - no firmware errors should be detected
    assert total_errors == ERROR_TOLERANCE

    d585_errors = sorted((D585_KNOWN_ERRORS | D585_GMSL_KNOWN_ERRORS) & {e['description'] for e in error_summary['known_errors']})
    if d585_errors:
        pytest.xfail(f"RSDEV-18434, RSDEV-18358 (SDP over USB) - D585 reports {', '.join(d585_errors)}")

    log.info("Firmware error monitoring test completed successfully")


@pytest.mark.device_exclude("D500*")  # 0x4D is a D400 FW command
def test_injected_error_reported_once(test_device):
    device, _ = test_device
    if not error_polling_expected(device):
        pytest.skip("GMSL FW error polling needs FW 5.17.6 and d4xx driver 1.0.7.6")
    if device.get_info(rs.camera_info.camera_locked) == "YES":
        pytest.skip("FW rejects error injection on locked cameras")

    depth_sensor = device.first_depth_sensor()
    assert depth_sensor.supports(rs.option.error_polling_enabled)

    notifications = []
    received = threading.Event()

    def on_notification(n):
        log.debug("notification: %s (%s)", n.get_description(), n.get_category())
        notifications.append(n.get_description())
        received.set()

    depth_sensor.set_notifications_callback(on_notification)
    assert depth_sensor.get_option(rs.option.error_polling_enabled) == 1

    proto = rs.debug_protocol(device)
    reply = list(proto.send_and_receive_raw_data(proto.build_command(OPCODE_TRIGGER_ERROR, ERROR_ID_REC_ERROR)))
    assert reply[:4] == [OPCODE_TRIGGER_ERROR, 0, 0, 0], f"HWM error injection rejected: {reply[:8]}"

    assert received.wait(NOTIFICATION_TIMEOUT_S),         f"no FW error notification within {NOTIFICATION_TIMEOUT_S} [sec] of injecting error {ERROR_ID_REC_ERROR}"
    time.sleep(SETTLE_AFTER_FIRST_S)

    log.info("notifications: %s", notifications)
    assert notifications == ["REC error"]
