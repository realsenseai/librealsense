---
name: d585-config-mode
description: Switch a connected D585 between dedicated color sensor (3C) and dual RGB (2C) configuration. Use when a D585 is in 3C and a check needs 2C, or the other way around.
---

# Switching a D585 between 3C and 2C

## Background

A D585 runs in one of two sensor configurations, selected by `RS2_OPTION_SENSORS_CONFIG_MODE` on the depth sensor:

| Value | Configuration | Product name (e.g.) |
|---|---|---|
| 0 | Dedicated color sensor (3C) | `RealSense D585` / `RealSense D585 Prototype` |
| 1 | Dual RGB (2C) | `RealSense D585 Dual RGB` / `RealSense D585 Proto Dual RGB` |

- The new value takes effect only after a `hardware_reset()`; the camera then re-enumerates under a different PID and name, same serial.
- The option exists only on FW 7.58.40897.13078 or newer (see `src/ds/d500/d500-device.cpp`); it cannot be set while streaming.
- The lab default is 3C. Put the camera back when you are done.

## Switching

Run [toggle-d585-config-mode.py](toggle-d585-config-mode.py) with a `pyrealsense2` built from the branch under test:

```bash
PYTHONPATH=<build>/Release python3 .claude/skills/d585-config-mode/toggle-d585-config-mode.py        # toggle
PYTHONPATH=<build>/Release python3 .claude/skills/d585-config-mode/toggle-d585-config-mode.py 1      # -> 2C
PYTHONPATH=<build>/Release python3 .claude/skills/d585-config-mode/toggle-d585-config-mode.py 0 <sn> # -> 3C, that camera
```

It prints the current mode, sets the option, resets, waits up to ~33 s for the camera to come back, and prints the new
name and mode. It exits non-zero if no camera is found, the option is not supported, or the camera does not come back.

Other ways to switch: the realsense-viewer device "more" menu (`Switch to Dual-RGB Mode` / `Switch to Dedicated-RGB Mode`,
disabled while streaming), or `rspy.d585_config.ensure( serial, 'dual_rgb' )` inside the test infra.

## Pytest

No manual switch is needed for pytest: device tests on a switchable D585 also run in 2C (param `<serial>-dual-rgb`) and
the session puts the camera back in 3C at the end (`unit-tests/py/rspy/d585_config.py`, see the `pytest-infra` skill).
Use `--device "Dual RGB"` to run only the 2C instances. Switch manually only for checks outside pytest (viewer, examples, tools).
