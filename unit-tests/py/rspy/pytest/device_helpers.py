# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

"""Device resolution from markers and CLI filters."""

import logging
from typing import List

from rspy import devices, d585_config

log = logging.getLogger('librealsense')


def split_cli_patterns(patterns):
    """Flatten a list of patterns by splitting each entry on commas.

    Supports both repeated flags (``--exclude-device D555 --exclude-device D585S``)
    and a single flag with a comma-separated value (``--exclude-device 'D585 Proto,D585S'``),
    so device names containing spaces stay intact. Matches the legacy
    run-unit-tests.py behavior.
    """
    out = []
    for p in patterns or []:
        out.extend(s.strip() for s in p.split(',') if s.strip())
    return out


def _exclude_patterns(markers, cli_excludes):
    """device_exclude marker patterns followed by the (already split) --exclude-device ones"""
    patterns = [m.args[0] for m in markers if m.name == 'device_exclude' and m.args]
    for pat in patterns:
        log.debug(f"Excluding devices matching pattern: {pat}")
    return patterns + list(cli_excludes)


def _build_sn_filter(markers, cli_includes=None, cli_excludes=None):
    """Build a ``passes(sn) -> bool`` callable that applies all three filter layers.

    The returned callable returns True only when *sn* clears:

    1. **Exclusion**: serial not in the set derived from ``device_exclude`` markers
       and *cli_excludes*.
    2. **Inclusion allowlist**: serial is in the set derived from *cli_includes*,
       or *cli_includes* is empty (no restriction).
    3. **Connection-type**: serial satisfies any ``device_type`` /
       ``device_type_exclude`` markers.

    *cli_includes* / *cli_excludes* may be raw option strings (comma-separated
    names in a single entry) or already-split lists — ``split_cli_patterns`` is
    applied internally either way.
    """
    cli_includes = split_cli_patterns(cli_includes)
    cli_excludes = split_cli_patterns(cli_excludes)

    # --- exclusion set ---
    exclude_patterns = _exclude_patterns(markers, cli_excludes)
    excluded_sns: set = set()
    for pattern in exclude_patterns:
        excluded_sns.update(devices.by_spec(pattern, []))

    # --- inclusion allowlist (None = no restriction) ---
    included_sns = None
    if cli_includes:
        included_sns = set()
        for inc in cli_includes:
            included_sns.update(devices.by_spec(inc, []))

    # --- connection-type sets ---
    required_types, excluded_types = _build_type_sets(markers)

    def passes(sn):
        if sn in excluded_sns:
            return False
        if included_sns is not None and sn not in included_sns:
            return False
        return _passes_connection_type(sn, required_types, excluded_types)

    return passes


def find_matching_devices(device_markers, each=True, cli_includes=None, cli_excludes=None):
    """Resolve device markers + CLI filters into a list of matching serial numbers.

    Returns (matching_sns, had_candidates):
        matching_sns: list of serial numbers that passed all filters
        had_candidates: True if devices matched the pattern before exclusions were applied
    """
    matching_sns = []
    had_candidates = False

    passes = _build_sn_filter(device_markers, cli_includes, cli_excludes)

    for marker in device_markers:
        if marker.name not in ['device', 'device_each'] or not marker.args:
            continue

        # device_each("D555", "D585") matches any of its patterns
        patterns = marker.args if marker.name == 'device_each' else marker.args[:1]
        for pattern in patterns:
            log.debug(f"Looking for devices matching pattern: {pattern}")

            for sn in devices.by_spec(pattern, []):
                had_candidates = True
                if not passes(sn):
                    continue
                if sn not in matching_sns:
                    matching_sns.append(sn)
                    log.debug(f"  Found matching device: {devices.get(sn).name} ({sn})")
                if not each:
                    return matching_sns, had_candidates

    return matching_sns, had_candidates


_MISSING_SENTINEL_PREFIX = "__MISSING__:"
_SKIP_SENTINEL_PREFIX = "__SKIP__:"


def _build_type_sets(markers):
    """Return (required_types, excluded_types) from device_type / device_type_exclude markers."""
    required = set()
    excluded = set()
    for m in markers:
        if m.name == 'device_type' and m.args:
            required.add(m.args[0].upper())
            log.debug(f"Requiring devices with connection type: {m.args[0]}")
        elif m.name == 'device_type_exclude' and m.args:
            excluded.add(m.args[0].upper())
            log.debug(f"Excluding devices with connection type: {m.args[0]}")
    return required, excluded


def _passes_connection_type(sn, required_types, excluded_types):
    """Return True if the device at sn satisfies the connection-type filters."""
    if not required_types and not excluded_types:
        return True
    dev = devices.get(sn)
    conn_type = (getattr(dev, 'connection_type', None) or "").upper() if dev else ""
    if required_types and conn_type not in required_types:
        log.debug(f"  Device {dev.name if dev else sn} ({sn}) skipped: connection type {conn_type!r} not in {required_types}")
        return False
    if conn_type in excluded_types:
        log.debug(f"  Device {dev.name if dev else sn} ({sn}) excluded by connection type {conn_type!r}")
        return False
    return True


def _pattern_excluded(pattern, cli_excludes):
    """True when a device() pattern is covered by an --exclude-device spec textually
    (no enumerated device to compare against): same name, or a wildcard spec whose
    prefix the pattern starts with or product line it names (D43* and D400* both cover D435)."""
    pattern = pattern.strip().upper()
    for spec in split_cli_patterns(cli_excludes):
        spec = spec.upper()
        if spec.endswith('*'):
            prefix = spec[:-1]
            if pattern.startswith(prefix) or _product_line_of(pattern) == prefix:
                return True
        elif spec == pattern:
            return True
    return False


def _product_line_of(product):
    """D455 -> D400; D555/D585S -> D500 (same rule as rspy.device_map)"""
    if product.startswith('D4'):
        return 'D400'
    if product.startswith('D5'):
        return 'D500'
    return None


def resolve_device_each_serials(metafunc):
    """Expand @device_each and @device markers into parametrized test instances.

    Called from the pytest_generate_tests hook. Resolves exclude/include patterns from
    both markers and CLI options, then calls metafunc.parametrize() with matching serials
    at *module* scope, so module-scoped fixtures (``module_device_setup``, ``test_context``,
    ``test_device``) are reused across all test functions sharing the same device.

    - ``device_each(pattern, ...)``: one instance per device matching any pattern.  When no device
      matches (and there is no coexisting single-spec ``device()``), a single
      ``__SKIP__:patterns`` sentinel instance is parametrized so the test is
      collected and skipped by ``module_device_setup``.
    - ``device(pattern)`` (single-spec form): exactly one instance using the first matching
      device.  If no device matches, a ``__MISSING__:pattern`` sentinel is added so that
      the test still runs and ``module_device_setup`` can call pytest.fail() for it.
    - ``device("A", "B", ...)`` (multi-spec): one instance with a *list* serial value,
      resolved via ``find_matching_devices_multi``.  If not enough devices are present,
      a ``__MISSING__:`` sentinel (string) is parametrized so the fixture fails the test.
    """
    device_each_markers = [m for m in metafunc.definition.iter_markers("device_each")]
    single_device_markers = [
        m for m in metafunc.definition.iter_markers("device")
        if m.args and len(m.args) == 1
    ]
    multi_device_markers = [
        m for m in metafunc.definition.iter_markers("device")
        if m.args and len(m.args) > 1
    ]

    # Nothing to do if the test has no device markers at all.
    if not device_each_markers and not single_device_markers and not multi_device_markers:
        return

    all_markers = list(metafunc.definition.iter_markers())
    cli_includes = metafunc.config.getoption("--device", default=[])
    cli_excludes = metafunc.config.getoption("--exclude-device", default=[])

    # Multi-spec is mutually exclusive with the single-spec/device_each forms — it produces
    # exactly one parametrized instance whose value is a *list* of serials (or a sentinel
    # string on shortage).
    if multi_device_markers:
        marker = multi_device_markers[0]
        serial_numbers, _had_candidates = find_matching_devices_multi(
            all_markers, cli_includes=cli_includes, cli_excludes=cli_excludes)
        expected_count = len(marker.args)
        metafunc.fixturenames.append('_test_device_serial')
        if len(serial_numbers) < expected_count:
            patterns = '+'.join(marker.args)
            sentinel = f"{_MISSING_SENTINEL_PREFIX}{patterns}"
            metafunc.parametrize("_test_device_serial", [sentinel],
                                 ids=[f"MISSING-{patterns}"], scope="module")
        else:
            test_id = '+'.join(
                f"{devices.get(sn).name}-{sn}" if devices.get(sn) else sn
                for sn in serial_numbers)
            metafunc.parametrize("_test_device_serial", [serial_numbers],
                                 ids=[test_id], scope="module")
        return

    all_serials = []
    passes = _build_sn_filter(all_markers, cli_includes, cli_excludes)
    exclude_patterns = _exclude_patterns(all_markers, split_cli_patterns(cli_excludes))
    extras_excluded_types = {m.args[0].upper() for m in all_markers if m.name == 'extras_type_exclude' and m.args}

    def add_with_extras(sn, with_base=True):
        """a camera with extra configurations gets an instance per configuration (the same camera) after its base one"""
        for serial in ([sn] if with_base else []) + d585_config.extra_instances(sn, exclude_patterns, extras_excluded_types):
            if serial not in all_serials:
                all_serials.append(serial)

    for marker in device_each_markers:
        for pattern in marker.args:
            for sn in devices.by_spec(pattern, []):
                if passes(sn):
                    add_with_extras(sn)
            for sn in d585_config.switchable_to(pattern):   # a pattern naming only the extra configuration selects only that instance
                if passes(sn):
                    add_with_extras(sn, with_base=False)

    # Each single-spec ``device()`` marker independently contributes one parametrized
    # instance (the first matching device, or a sentinel if none).  Multiple stacked
    # markers like ``device("D400*"), device("D500*")`` therefore produce *two*
    # instances and the test runs once per family — the test body is responsible for
    # reverting any device-state changes so the shared rs.context() stays clean.
    #
    # Two sentinel cases mirror the resolution logic for device_each:
    #   had_raw_match=True  → device exists but was filtered (exclude/type) → SKIP
    #   had_raw_match=False → no device of this pattern in the lab          → MISSING
    for marker in single_device_markers:
        pattern = marker.args[0]
        found_sn = None
        had_raw_match = False
        for sn in devices.by_spec(pattern, []):
            had_raw_match = True
            if passes(sn):
                found_sn = sn
                break
        if found_sn is not None:
            add_with_extras(found_sn)
        elif had_raw_match or _pattern_excluded(pattern, cli_excludes):
            # Excluded on the CLI (e.g. the map-check reported it missing): a skip,
            # not an unattributed failure, even though nothing of that pattern enumerated
            sentinel = f"{_SKIP_SENTINEL_PREFIX}{pattern}"
            if sentinel not in all_serials:
                all_serials.append(sentinel)
        else:
            sentinel = f"{_MISSING_SENTINEL_PREFIX}{pattern}"
            if sentinel not in all_serials:
                all_serials.append(sentinel)

    # device_each with no matches (either no candidates or all filtered): emit a SKIP
    # sentinel so the test parametrizes and module_device_setup can call pytest.skip().
    # Function-level markers are not visible to module-scoped fixtures via request.node
    # (which is the Module), so the fixture cannot detect a no-match device_each on its
    # own. The sentinel ensures consistent skip behavior whether the marker is at
    # module level or function level.
    if device_each_markers and not single_device_markers and not all_serials:
        patterns = ','.join(p for m in device_each_markers for p in m.args)
        all_serials.append(f"{_SKIP_SENTINEL_PREFIX}{patterns}")

    if all_serials:
        def _serial_id(sn):
            if sn.startswith(_MISSING_SENTINEL_PREFIX):
                return f"MISSING-{sn[len(_MISSING_SENTINEL_PREFIX):]}"
            if sn.startswith(_SKIP_SENTINEL_PREFIX):
                return f"SKIP-{sn[len(_SKIP_SENTINEL_PREFIX):]}"
            return d585_config.test_id(sn)

        ids = [_serial_id(sn) for sn in all_serials]
        metafunc.fixturenames.append('_test_device_serial')
        # scope="module" groups tests in the same module that share a device serial,
        # so module_device_setup / test_context / test_device set up once per device.
        metafunc.parametrize("_test_device_serial", all_serials, ids=ids, scope="module")


def find_matching_devices_multi(device_markers, cli_includes=None, cli_excludes=None):
    """Resolve a multi-device marker into a list of unique serial numbers.

    Supports device("D400*", "D400*") meaning "need 2 unique D400 devices",
    or device("D400*", "D500*") meaning "need one D400 and one D500".
    Each spec grabs a unique device not already taken by a previous spec
    (same logic as legacy devices.by_configuration).

    Returns (matching_sns, had_candidates):
        matching_sns: list of serial numbers, one per spec
        had_candidates: True if any devices matched before exclusions
    """
    # Find the multi-device marker (only one expected)
    specs = []
    for marker in device_markers:
        if marker.name == 'device' and marker.args:
            specs = list(marker.args)
            break

    if not specs:
        return [], False

    passes = _build_sn_filter(device_markers, cli_includes, cli_excludes)

    # Resolve each spec to a unique device (like legacy by_configuration)
    matching_sns = []
    taken: set = set()
    had_candidates = False

    for spec in specs:
        found = False
        for sn in devices.by_spec(spec, []):
            had_candidates = True
            if sn in taken or not passes(sn):
                continue
            matching_sns.append(sn)
            taken.add(sn)
            found = True
            log.debug(f"  Spec '{spec}' matched: {devices.get(sn).name} ({sn})")
            break
        if not found:
            log.debug(f"  Spec '{spec}' found no available device")

    return matching_sns, had_candidates


def is_jetson_platform():
    """Detect NVIDIA Jetson — some tests behave differently on embedded platforms."""
    try:
        with open('/proc/device-tree/model', 'r') as f:
            model = f.read()
            return 'jetson' in model.lower()
    except:
        return False


_fw_version_cache: dict = {}  # (serial, str(min_version), inclusive) -> True (set only on pass)


def require_min_fw_version(dev, min_version, feature_name="", inclusive=True):
    """Skip the test if the device FW does not meet the minimum version requirement.

    Caches the result per (device serial, min_version, inclusive) so the check
    runs at most once per module per device — subsequent calls for the same key
    are no-ops when the check already passed.  If the FW is too old, pytest.skip()
    is called (raising Skipped), so the cache entry is never written and every
    test that calls this function will also be skipped.

    Args:
        dev: RealSense device (rs.device).
        min_version: rsutils.version — the minimum acceptable FW version.
        feature_name: Optional name of the feature requiring this FW, included in
                      the skip message for clarity.
        inclusive: True (default) → require fw >= min_version (skip if fw < min).
                   False → require fw > min_version (skip if fw <= min).
    """
    import pytest
    import pyrealsense2 as rs
    import pyrsutils as rsutils

    serial = dev.get_info(rs.camera_info.serial_number)
    key = (serial, str(min_version), inclusive)
    if key in _fw_version_cache:
        return
    if not dev.supports(rs.camera_info.firmware_version):
        pytest.skip("Device does not support firmware version info")
    fw_version = rsutils.version(dev.get_info(rs.camera_info.firmware_version))
    should_skip = (fw_version < min_version) if inclusive else (fw_version <= min_version)
    if should_skip:
        op = ">=" if inclusive else ">"
        feature_str = f" ({feature_name})" if feature_name else ""
        pytest.skip(f"FW version {fw_version} does not meet minimum {op} {min_version}{feature_str}, skipping test...")
    _fw_version_cache[key] = True


def require_min_driver_version(dev, min_version, feature_name=""):
    """Skip the test if the MIPI driver (Jetson GMSL) is older than min_version, or its version is unknown.

    Args:
        dev: RealSense device (rs.device).
        min_version: rsutils.version — the minimum acceptable driver version.
        feature_name: Optional name of the feature requiring this driver, included in the skip message.
    """
    import pytest
    import pyrealsense2 as rs
    import pyrsutils as rsutils

    if not dev.supports(rs.camera_info.mipi_driver_version):
        pytest.skip("MIPI driver version unknown")
    driver = rsutils.version(dev.get_info(rs.camera_info.mipi_driver_version))
    if driver < min_version:
        feature_str = f" ({feature_name})" if feature_name else ""
        pytest.skip(f"MIPI driver {driver} does not meet minimum >= {min_version}{feature_str}, skipping test...")


def require_compressed_frame_size(dev, on_gpu):
    """Skip the test over GMSL where a compressed frame's encoded size is unknown: zero-copy builds, whose frames are
    on the GPU (rs.gpu_frame), find it themselves; other builds need it from the MIPI driver, since 1.0.9.3."""
    import pyrealsense2 as rs
    import pyrsutils as rsutils

    if dev.get_info(rs.camera_info.connection_type) == "GMSL" and not on_gpu:
        require_min_driver_version(dev, rsutils.version("1.0.9.3"), "encoded size of compressed frames")


def is_d585_on_gmsl(dev):
    """True when the device is a D585 connected over GMSL"""
    import pyrealsense2 as rs

    return "D585" in dev.get_info(rs.camera_info.name) and dev.supports(rs.camera_info.connection_type) \
        and dev.get_info(rs.camera_info.connection_type) == "GMSL"


REQUIRES_FLAGS = ('fw', 'option', 'sensor')
KNOWN_ISSUE_FLAGS = ('device', 'fw', 'fw_below', 'device_type', 'reason', 'run')


def parse_fw_version(text):
    """'7.62', '7.62.40621' or '7.62.40621.11153' -> (7, 62, 40621, 11153); missing parts are 0."""
    parts = str(text).split('.')
    if not 2 <= len(parts) <= 4 or not all(p.isdigit() for p in parts):
        raise ValueError(f"FW version {text!r} is not like 7.62 or 7.62.40621.11153")
    return tuple(int(p) for p in parts) + (0,) * (4 - len(parts))


def check_fw_requirement(fw):
    """Raise ValueError on an unparsable ``requires(fw=)`` version, or on a key an earlier key always matches first."""
    keys = list(fw) if isinstance(fw, dict) else []
    for version in (fw.values() if isinstance(fw, dict) else [fw]):
        if version is not None:   # None: no minimum for that spec
            parse_fw_version(version)
    for i, key in enumerate(keys):
        first = next((k for k in keys[:i] if k.upper() in key.upper() or _pattern_excluded(key, [k])), None)
        if first:
            raise ValueError(f"fw key {key!r} never applies: {first!r} before it matches first")


def unmet_requirement(device, requires_markers):
    """Why the device fails the ``requires`` markers, or None; reads its last-enumerated handle, so FW flashed earlier counts."""
    if not requires_markers or not device:
        return None
    import pyrealsense2 as rs
    dev = device.handle
    if dev.is_in_recovery_mode() or not dev.supports(rs.camera_info.firmware_version):
        return None
    fw = dev.get_info(rs.camera_info.firmware_version)
    sensors = dev.query_sensors()
    sensor_names = [s.get_info(rs.camera_info.name) for s in sensors]
    for marker in requires_markers:
        min_fw = marker.kwargs.get('fw')
        if isinstance(min_fw, dict):
            min_fw = next((v for spec, v in min_fw.items() if device.serial_number in devices.by_spec(spec, [])), None)
        if min_fw and parse_fw_version(fw) < parse_fw_version(min_fw):
            return f"{device.name} FW {fw} is below the required {min_fw}"
        options = marker.kwargs.get('option', [])
        options = options if isinstance(options, (list, tuple)) else [options]
        if options and not any(s.supports(o) for s in sensors for o in options):
            return f"{device.name} has no {' or '.join(map(str, options))} option"
        sensor = marker.kwargs.get('sensor')
        if sensor and sensor not in sensor_names:
            return f"{device.name} has no {sensor} sensor"
    return None


def known_issue_xfail(device, known_issue_markers, instance=None):
    """xfail() kwargs of the first ``known_issue(ticket, device=, fw=, fw_below=, device_type=, reason=, run=)`` marker
    that matches the camera (a device_each-style spec), its FW (fw= this version and up, fw_below= every version below
    this one, e.g. a golden FW without the fix) and its connection type ("USB", "GMSL", "DDS"), or None;
    no device= / fw= / fw_below= / device_type= matches any camera.
    A "Dual RGB" spec matches only the dual RGB run of the camera, the test instance id passed as `instance`."""
    for marker in known_issue_markers:
        spec, min_fw, below_fw = marker.kwargs.get('device'), marker.kwargs.get('fw'), marker.kwargs.get('fw_below')
        if spec and 'DUAL RGB' in spec.upper():
            matches = device and d585_config.runs_last(instance) and d585_config.matches_dual_rgb(spec, device)
        else:
            matches = not spec or (device and device.serial_number in devices.by_spec(spec, []))
        if not matches:
            continue
        device_type = marker.kwargs.get('device_type')
        if device_type and (not device or not _passes_connection_type(device.serial_number, {device_type.upper()}, set())):
            continue
        if min_fw or below_fw:
            import pyrealsense2 as rs
            dev = device.handle if device else None
            if not dev or dev.is_in_recovery_mode() or not dev.supports(rs.camera_info.firmware_version):
                continue
            fw = parse_fw_version(dev.get_info(rs.camera_info.firmware_version))
            if (min_fw and fw < parse_fw_version(min_fw)) or (below_fw and fw >= parse_fw_version(below_fw)):
                continue
        reason = ' - '.join(filter(None, (marker.args[0], marker.kwargs.get('reason'))))
        return dict(reason=reason, run=marker.kwargs.get('run', True), strict=False)
    return None


def skip_d585_on_gmsl(dev, reason):
    """Skip the test when the device is a D585 connected over GMSL.

    For a test that other SKUs or transports also run, where the ``device_type_exclude`` marker
    cannot express the SKU + transport combination.
    """
    import pytest

    if is_d585_on_gmsl(dev):
        pytest.skip(reason)


def select_target_device(devices_list, module_device_setup):
    """
    Pick the right pyrealsense2 device from `devices_list` for the current test.

    `module_device_setup` is whatever the `module_device_setup` fixture yielded:
      - str  -- a single parametrized serial number; pick the device with that SN
                or raise `pytest.fail` if it isn't visible in `devices_list`.
      - list -- a multi-device marker was used; this caller should be using the
                `test_devices` (plural) fixture instead. Log a warning and fall
                back to `devices_list[0]` to preserve pre-existing behavior.
      - None -- no device parametrization (test without a device() marker);
                pick `devices_list[0]`.

    On CI rigs without a hub -- e.g. Jetson with D457 on MIPI and D436 on USB --
    every device stays enumerated regardless of which one was "enabled" for the
    test, so the fixture must filter by SN rather than blindly pick index 0.
    """
    import pytest
    import pyrealsense2 as rs

    if isinstance(module_device_setup, list):
        log.warning(
            "test_device/function_scoped_device fixture invoked with a multi-device marker; "
            "use test_devices instead. Falling back to devices_list[0]."
        )
        return devices_list[0]
    target_sn = module_device_setup if isinstance(module_device_setup, str) else None
    if target_sn:
        for d in devices_list:
            if d.supports(rs.camera_info.serial_number) \
               and d.get_info(rs.camera_info.serial_number) == target_sn:
                return d
        visible = [d.get_info(rs.camera_info.serial_number)
                   for d in devices_list if d.supports(rs.camera_info.serial_number)]
        pytest.fail(f"Target device {target_sn} not visible in context (visible: {visible})")
    return devices_list[0]
