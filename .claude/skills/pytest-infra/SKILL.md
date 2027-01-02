---
name: pytest-infra
description: Choose, design and write librealsense tests (pytest-*.py) - where a test goes, gating/nightly/weekly tier, markers, fixtures, assertions, FW gating, temp files - or change the pytest infrastructure (conftest.py, rspy/pytest). Use before adding or extending any test, or modifying conftest.py / rspy.
---

# Pytest Tests & Infrastructure

## When to Use This Skill

- Adding a new Python test (`pytest-*.py`) under `unit-tests/`
- Modifying pytest infrastructure (`conftest.py`, `py/rspy/pytest/`, `py/rspy/devices.py`, hub modules)

All Python tests run under pytest. `run-unit-tests.py` is kept only for C++ tests (see the `testing` skill).

## Key Files

| File | Purpose |
|---|---|
| `unit-tests/conftest.py` | Hooks, fixtures, CLI flags, marker registration, default 200s timeout |
| `py/rspy/pytest/device_helpers.py` | Device parametrization (`device_each`), `require_min_fw_version`, `require_min_driver_version` |
| `py/rspy/pytest/collection.py` | Collection filtering: context gating, `--live`, priority ordering |
| `py/rspy/pytest/logging_setup.py` | Per-test log files, terminal summary |
| `py/rspy/pytest/cli.py` | Legacy CLI flag translation (e.g. `-r` → `-k`) |
| `py/rspy/pytest/plugins.py` | Required pytest plugin registry |
| `py/rspy/pytest/tool_runner.py` | `run_tool()` — run an SDK tool (rs-fw-update, rs-enumerate-devices, ...) with its output in the test log; use it instead of `subprocess.run` |
| `py/rspy/devices.py` | Device discovery, hub port control (`enable_only()`) |

## Test Design Rules

1. **Extend before adding**: search `unit-tests/` for a test file already covering the same feature (same option, stream, sensor, API) and add a test case (new test function or parametrization) there. A new file is right only when the feature deserves its own (own setup/fixtures, own device gating, or a large standalone feature); never duplicate the setup and scope of an existing file.
2. **pytest over C++**: write pytest (`pytest-*.py`). Add a C++ test (`test-*.cpp`) only when it is a must: the behavior is reachable only from internal C++ code not exposed to Python, or it is a C/C++ API-specific contract.
3. **Non-live over live**: if the behavior can be tested without a camera (pure logic, parsing, processing blocks on synthetic frames, rsutils, recorded/playback data, infra mocks), make it non-live (no device marker) so it runs on GitHub Actions for every PR and saves lab time.
4. **Tiered timing**: the whole run, all tests together, must stay ~30 min for gating (every PR), ~1.5 h for nightly and ~5 h for weekly. Cover each feature in tiers:
   - **Gating** (no context marker): every feature gets a SHORT test of its main path — seconds to tens of seconds, one representative device/profile, few iterations, no long fixed sleeps (wait on a condition), no repeated hw-reset or FW update, `device_each` only on the devices the change affects, and the default 200s timeout. Nothing important should exist only in nightly/weekly.
   - **Nightly** (`pytest.mark.context("nightly")`): only when more stability or more configurations need checking — more iterations, profiles/resolutions, devices, longer streaming.
   - **Weekly** (scale up via `test_context_var` when `weekly` is in the context): only when even more is needed — long-duration stress, exhaustive sweeps.
   - Prefer one test whose iterations/configurations scale by context over separate gating/nightly/weekly copies.
   - PR checks run the nightly tests of the `pytest-*.py` files the PR changes (LibCI passes `--context 'changed:<path under unit-tests>'` per file), on golden FW only. They never run a weekly test, a viewer GUI test, or a nightly test in a file the PR doesn't change. When the PR adds, changes or affects one of those, link a passing LibCI run in that context in the PR, filtered with `-r` (a pytest `-k` expression: `or`, never `|`): `-r '<test name>'`, or `-r 'fw-update or <test name>'` when it needs the FW the CI flashes first (e.g. `-r 'fw-update or ddt'`).
   - A rate/FPS window starts at the first frame, so a slow-starting device (GMSL) doesn't fail it.
5. **Isolation**: when a test starts several sensors, each `open()`/`start()` goes inside the `try`/fixture and cleanup stops only what started (a single `pipe.start()` may come before the `try`, as in the Minimal example); viewer GUI tests close dialogs on the failure path too; a test that writes device state (calibration, flash) checks before writing and restores once. A test must pass when run alone.
6. **Exact device scope**: a spec matches every device whose name contains it (`D585` also matches D585S) and `X*` the whole product line; check `by_spec()` in `py/rspy/devices.py` (`d585_config.matches_dual_rgb()` for `Dual RGB`) for what a spec covers. Markers and in-test gates cover exactly the devices the test plan names (`device_exclude`). Prefer selecting by capability (`requires(sensor=...)`, `D400*` plus excludes) over a fixed SKU list. Use a runtime skip only when no marker (`device_exclude`, `requires`) can express the gate; it then names the exact SKUs and raises for anything else.
7. **Robust assertions**: nothing that depends on scene content or lighting (e.g. MJPEG frame sizes varying), or passes only because it reads before a FW delay.
8. **FW gating**: gate on the minimum FW with `requires(fw=...)` / `require_min_fw_version` (and on the MIPI driver with `require_min_driver_version`): FW below the minimum skips; FW at or above it that lacks the feature fails.
9. **Record / playback**: a new stream, format, metadata field or option gets a case in `unit-tests/live/rec-play/` that records it and checks the played-back value.
10. **Fails on the bug**: a test for a fix must fail on the old code: distinct values so a swap shows, a limit strictly below the bug's symptom, and a check of the feature's effect (the guard raising, the metadata bit), not just frames arriving.
11. **Timestamps**: `get_timestamp()` in the global time domain can step; assert on frame numbers or `frame_timestamp` metadata. Restore `global_time_enabled` after `stop()`, before `close()`.
12. **Refusal and acceptance**: a test of a refused combination also covers the case the change now admits, and checks its frames arrive.
13. **Don't reduce coverage**: a changed test keeps checking what the old one did (every frame, every mode it ran on); pick a profile the mode offers instead of skipping.
14. **Runs in CI**: select devices and transports LibCI has (its D555s are DDS only). A case that needs a different device count goes in its own file, not into a module whose fixtures wait for one device.

## Adding a New Test

1. **Location and name**: put the file in the matching topic directory (e.g. `unit-tests/live/frames/`) named `pytest-<name>.py`. Start with the copyright header (current year).
2. **Pick markers** (module-level `pytestmark = [...]` or per test):

   | Need | Marker |
   |---|---|
   | Any one matching device | `pytest.mark.device("D400*")` |
   | Run once per matching device | `pytest.mark.device_each("D400*")` |
   | Each device matching any of several patterns | `pytest.mark.device_each("D555", "D585")` |
   | Several devices at once (with `test_devices`) | `pytest.mark.device("D400*", "D500*")` |
   | Exclude SKUs | `pytest.mark.device_exclude("D401")` |
   | Only / never on a connection type | `pytest.mark.device_type("GMSL")` / `pytest.mark.device_type_exclude("DDS")` |
   | Whole file needs a FW / option / sensor (module-level only, every flag optional) | `pytest.mark.requires(fw="7.62", option=rs.option.gyro_sensitivity, sensor="Motion Module")` — `fw` may be per camera, keyed by `device_each`-style specs: `{"D585S": None, "D585": "7.62.40621.11153", "D400*": "5.17"}` — `"D585"` also matches D585 Prototype / D585S, so the first matching key wins (collection fails on a key an earlier one shadows); `None` or no match = no minimum. `option` may be a list (any one) |
   | Nightly / weekly only | `pytest.mark.context("nightly")` |
   | Needs a DDS build | `pytest.mark.dds` |
   | Run earlier / later (default 500) | `pytest.mark.priority(100)` |
   | Longer than the 200s default | `pytest.mark.timeout(600)` |
   | Known flaky | `pytest.mark.flaky(reruns=2)` — **`reruns=`, never `retries=`** (silently ignored, guarded by an infra test) |
   | Fails or is unstable, with an open ticket | `pytest.mark.known_issue("RSDEV-123", device="D585S", fw="8.62.47520", reason="...")` — non-strict xfail; `device` (a `device_each`-style spec), `fw` (this FW and up), `fw_below` (every FW below this one, e.g. a golden FW that lacks the fix) and `device_type` (connection type, as the `device_type` marker) are optional filters; `run=False` for a test that can leave the camera stuck |

   - Exclude unsupported SKUs/transports with markers so they are skipped at collection — don't `pytest.skip()` at runtime for that.
   - When every test of a file needs a FW version, option or sensor, use `requires`, not a check in the body: it is evaluated before the camera is powered (no power cycle for a skip) and honors FW flashed earlier in the session. It skips the whole file, so a requirement of only some tests stays in those tests (`require_min_fw_version`, `pytest.skip`).
   - A test that fails or is unstable because of a FW / SDK / driver bug gets a ticket and `known_issue("<ticket>", ...)` until the fix lands: the run stays green, the result shows as XFAIL (XPASS once fixed), and `git grep known_issue` lists what is open. Don't skip it, relax its thresholds or hand-roll `pytest.mark.xfail` for that. Narrow it with `device=` / `fw=` / `fw_below=` / `device_type=` to where it fails, and remove the marker when the ticket is fixed.
   - A `device` / `device_each` test on a D585 that can switch to dual RGB also runs on it in dual RGB (param `<serial>-dual-rgb`), after all the dedicated sensor runs. Add `pytest.mark.device_exclude("Dual RGB")` to keep a test dedicated sensor-only; multi-device tests stay dedicated sensor-only.
   - Don't add `pytest.mark.live`; `--live` filtering is derived from the `device` markers.
   - A new custom marker must be registered in `conftest.py:pytest_configure`.
3. **Pick the lowest fixture you need**:

   | You need | Fixture |
   |---|---|
   | Device + context | `test_device` → `(dev, ctx)` |
   | D585S in service mode (no-op for others) | `test_device_wrapped` |
   | Several devices | `test_devices` → `([dev, ...], ctx)` |
   | Only a context | `test_context` |
   | Hub setup only, own context (e.g. DDS settings) | `module_device_setup` |
   | Active `--context` tags (plus `nightly` in a file the PR changes) | `test_context_var` |
   | LibRS debug log in this file's log (under `--debug`) | `rs_debug_log` — never `rs.log_to_console()` |
   | No device | none |

   The first test in a file recycles the device via the hub; later tests in the file reuse it.
4. **Write the test body**:
   - **Pin every pipeline to the device under test**: `cfg.enable_device(dev.get_info(rs.camera_info.serial_number))` (or `pipe.set_device(dev)`). The fixture context sees every connected camera, and on hubless rigs (GMSL / Jetson, DDS) the other cameras stay visible, so an unpinned pipeline streams the first camera that can serve the config — the test then fails, or passes on the wrong camera. This holds for `rs.pipeline(ctx)` too, and for helpers that build their own pipeline (pass `dev` in).
   - Logging: `import logging; log = logging.getLogger(__name__)`.
   - Hard stop: `assert`. To keep looping and report every failure: `from pytest_check import check` (`check.equal`, `check.is_true`, `check.almost_equal(a, b, abs=tol)`).
   - Minimum FW for the whole file: `requires(fw=...)` above. For a single test: `require_min_fw_version(dev, rsutils.version(5, 15, 0, 0), "FEATURE")` from `rspy.pytest.device_helpers` — no inline version checks. The MIPI (Jetson GMSL) driver has the same gate: `require_min_driver_version(dev, rsutils.version(1, 0, 8, 19), "FEATURE")`; reuse it instead of writing a driver check.
   - Files written by the test go under the `tmp_path` fixture, never `tempfile.mkdtemp()`.
   - Don't wrap the test in `try/except`; let pytest report the exception. Expected exceptions: `with pytest.raises(...)`. Test-scoped cleanup: a `yield` fixture. If you must catch, keep the original error (`raise` or `pytest.fail(f"...: {e}")`), never `except: pass`.
   - Reuse helpers (`rspy.snippets`, `rspy.pytest.device_helpers`) before writing new ones. Helper module names must be unique across `unit-tests/` (pytest imports all of them in one process).
   - A test that depends on an earlier one: the earlier test sets a flag in a module-level dict, dependents `pytest.skip()` when it's missing.
5. **Run it locally** from `unit-tests/`: `python -m pytest -v live/frames/pytest-<name>.py`. Don't use `-s` when you need the per-test log files.

### Minimal example

```python
# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) <current year> RealSense, Inc. All Rights Reserved.

import pytest
import pyrealsense2 as rs
import logging
log = logging.getLogger(__name__)

pytestmark = [pytest.mark.device_each("D400*")]

def test_depth_streaming(test_device):
    dev, ctx = test_device
    pipe = rs.pipeline(ctx)
    cfg = rs.config()
    cfg.enable_device(dev.get_info(rs.camera_info.serial_number))
    cfg.enable_stream(rs.stream.depth, rs.format.z16, 30)
    pipe.start(cfg)
    try:
        frames = pipe.wait_for_frames()
    finally:
        pipe.stop()
    assert frames.size() > 0
```

## Changing the Infrastructure

- **Infra regression tests** live in `unit-tests/infra-tests/`. They mock the hardware (no camera or pyrealsense2 needed) and run on GHA for every PR. Every change to `conftest.py` or `py/rspy/pytest/*.py` must pass `python -m pytest infra-tests/ -v` (from `unit-tests/`), and every new infra feature (marker, CLI flag, skip/fail rule) needs a test there. `test_e2e_*.py` files run real pytest subprocesses against the real `conftest.py` via `infra-tests/helpers.py:run_e2e()`.
- **New pytest plugin**: pin it in `unit-tests/requirements.txt` **and** add it to `REQUIRED_PYTEST_PLUGINS` in `py/rspy/pytest/plugins.py`. A missing plugin otherwise silently disables its CLI options; the registry makes `pytest_configure` fail loudly.
- **Hub ports**: `CombinedHub` numbers ports across hubs (Acroname first, then UniFi). `devices.enable_only()` derives the enabled ports on every call — don't add a cache.
