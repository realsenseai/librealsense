# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

"""Non-live regression tests for order-independent JSON comparisons."""

from rspy.json_compare import check_equal_jsons


def test_reordered_fields_inside_array():
    left = [{"id": 1, "gain": 8.0}, {"id": 2, "gain": 4.0}]
    right = [{"gain": 4.0000001, "id": 2}, {"gain": 8.0, "id": 1}]
    assert check_equal_jsons(left, right)
    assert not check_equal_jsons(left, right, epsilon=1e-9)


def test_nested_arrays_and_mixed_types():
    left = [None, "depth", 3, [1, 4], [2, 3], {"stream": "color"}]
    right = [[3, 2], 3, {"stream": "color"}, "depth", [4, 1], None]
    assert check_equal_jsons(left, right)


def test_duplicate_counts_still_matter():
    assert not check_equal_jsons([[1], [1], [2]], [[2], [2], [1]])


def test_float_noise_does_not_change_pairing():
    left = [{"id": 1, "gain": 1.0}, {"id": 2, "gain": 1.0}]
    right = [{"id": 1, "gain": 1.0000001}, {"id": 2, "gain": 1.0}]
    assert check_equal_jsons(left, right)


def test_mismatch_prints_only_the_unmatched_item(capsys):
    assert not check_equal_jsons([[1, 2], [3, 4]], [[4, 3], [1, 5]])
    out = capsys.readouterr().out
    assert out.count("Mismatch at") == 1
    assert "Mismatch at root[0]:" in out
