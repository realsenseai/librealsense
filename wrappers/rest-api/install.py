# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

"""
Install rest-api Python dependencies.

Installs pyrealsense2 from PyPI, or upgrades one pip installed: an old SDK misreads
newer cameras. A locally-built one, unknown to pip, is left alone. Then runs the
regular pip install of requirements.txt.

Usage:
    python3 install.py
"""

import subprocess
import sys
from importlib.metadata import distributions
from importlib.util import find_spec
from pathlib import Path


def main() -> int:
    here = Path(__file__).resolve().parent
    # Not imported to check: Windows can't replace a loaded module
    if find_spec("pyrealsense2") and not any(distributions(name="pyrealsense2")):
        print("pyrealsense2 is not from pip - leaving it as is")
    else:
        print("Installing the latest pyrealsense2 from PyPI")
        subprocess.check_call([sys.executable, "-m", "pip", "install", "--upgrade", "pyrealsense2"])

    print("Installing rest-api requirements")
    subprocess.check_call([sys.executable, "-m", "pip", "install", "-r", str(here / "requirements.txt")])
    return 0


if __name__ == "__main__":
    sys.exit(main())
