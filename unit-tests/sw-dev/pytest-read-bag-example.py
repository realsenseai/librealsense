# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import csv
import sys
from pathlib import Path

import pytest
import pyrealsense2 as rs


@pytest.fixture
def example(monkeypatch):
    examples = Path(__file__).resolve().parents[2] / 'wrappers' / 'python' / 'examples'
    monkeypatch.syspath_prepend(str(examples))
    monkeypatch.setitem(sys.modules, 'cv2', None)
    import read_bag_example
    return read_bag_example


def test_export_recorded_depth_once(example, capsys):
    recording = Path(__file__).resolve().parents[1] / 'resources' / 'single_depth_color_640x480.bag'
    example.main(['-i', str(recording), '--timestamps'])
    rows = list(csv.DictReader(capsys.readouterr().out.splitlines()))
    assert [int(row['frame_number']) for row in rows] == [169, 170]
    assert [float(row['timestamp_ms']) for row in rows] == pytest.approx([360815.089, 360981.765], abs=0.001)
    assert [row['timestamp_domain'] for row in rows] == ['hardware_clock', 'hardware_clock']


def test_timeout_while_playing_is_not_end_of_file(example):
    class StalledPipeline:
        def try_wait_for_frames(self, timeout_ms):
            return False, None

    class Playing:
        def current_status(self):
            return rs.playback_status.playing

    with pytest.raises(RuntimeError, match='Timed out'):
        example.write_timestamps(StalledPipeline(), Playing(), sys.stdout)
