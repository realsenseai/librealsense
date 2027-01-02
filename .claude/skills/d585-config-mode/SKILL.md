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
- D585F and D535F are 3C only (IR-only covers): the SDK never registers the option on them, so no newer pyrealsense2 or build helps.
- The lab default is 3C. Put the camera back when you are done.

## Getting pyrealsense2 -- leave the machine as you found it

The script needs a `pyrealsense2` that has `rs.option.sensors_config_mode` (SDK v2.58.4 or newer). Never install
anything to the system or the user's Python: no `sudo`, `apt`, `make install`, plain `pip install` / `pip install --user`,
udev rules or `ldconfig`. Use the first option that works, and only through `PYTHONPATH` for that one command:

1. **Already importable**: `python3 -c "import pyrealsense2 as rs; rs.option.sensors_config_mode"` succeeds -> run as is.
2. **Already built on the machine**: `find ~ -name 'pyrealsense2*.so' 2>/dev/null`. Prefer the build of the branch
   under test, else the newest. Run with `PYTHONPATH=<build>/Release`. Never delete or rebuild someone else's build.
3. **Not built: PyPI wheel into a temp folder** (needs internet access; wheels exist for x86_64 and aarch64, including GMSL on Jetson):
   ```bash
   T=$(mktemp -d /tmp/lrs-pip-XXXX)
   python3 -m pip install -q --no-cache-dir --target $T pyrealsense2
   PYTHONPATH=$T python3 .claude/skills/d585-config-mode/toggle-d585-config-mode.py 1
   rm -rf $T
   ```
   This tests the released SDK, not the branch. If the camera or FW is too new for it, use 4.
4. **Not built: temp build** of the `pyrealsense2` target only (about 5 min on 8 cores; a 3 GB Jetson needs `-j2` and much longer):
   ```bash
   T=$(mktemp -d /tmp/lrs-py-XXXX)
   cmake -S <source> -B $T -DCMAKE_BUILD_TYPE=Release -DBUILD_PYTHON_BINDINGS=ON -DBUILD_EXAMPLES=OFF -DBUILD_GRAPHICAL_EXAMPLES=OFF -DBUILD_TOOLS=OFF
   cmake --build $T --target pyrealsense2 -j8
   PYTHONPATH=$T/Release python3 .claude/skills/d585-config-mode/toggle-d585-config-mode.py 1
   rm -rf $T
   ```
   `<source>` is the checkout under test. If there is none, `git clone --depth 1 -b development` it inside `$T` too.

If a step needs something missing on the machine (`pip`, `python3-dev` headers, compiler, internet access), or the camera
needs udev rules / permissions it does not have, stop and ask the user. Don't install it yourself.
Remove every `/tmp/lrs-*` folder you made, including after a failure, and check that `python3 -c "import pyrealsense2"`
behaves as it did before you started.

## Switching

Run [toggle-d585-config-mode.py](toggle-d585-config-mode.py) with the `pyrealsense2` found above:

```bash
PYTHONPATH=<path> python3 .claude/skills/d585-config-mode/toggle-d585-config-mode.py        # toggle
PYTHONPATH=<path> python3 .claude/skills/d585-config-mode/toggle-d585-config-mode.py 1      # -> 2C
PYTHONPATH=<path> python3 .claude/skills/d585-config-mode/toggle-d585-config-mode.py 0 <sn> # -> 3C, that camera
```

It prints the current mode, sets the option, resets, waits up to ~33 s for the camera to come back, and prints the new
name and mode. With no serial it picks the first camera that can switch. It exits non-zero if none can (giving the reason, e.g. an F SKU), the camera does not come back, or it comes back in the wrong mode.

Other ways to switch: the realsense-viewer device "more" menu (`Switch to Dual-RGB Mode` / `Switch to Dedicated-RGB Mode`,
disabled while streaming), or `rspy.d585_config.ensure( serial, 'dual_rgb' )` inside the test infra.

## Pytest

No manual switch is needed for pytest: device tests on a switchable D585 also run in 2C (param `<serial>-dual-rgb`) and
the session puts the camera back in 3C at the end (`unit-tests/py/rspy/d585_config.py`, see the `pytest-infra` skill).
Use `--device "Dual RGB"` to run only the 2C instances. Switch manually only for checks outside pytest (viewer, examples, tools).
