# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import numpy as np
import pytest
import pyrealsense2 as rs

WIDTH, HEIGHT = 64, 48
D_BPP = 2
D_PACKED = WIDTH * D_BPP
Y, X = np.mgrid[0:HEIGHT, 0:WIDTH]
D0 = np.where((X + Y) % 2 == 0, 0, 1000 + X + 10 * Y).astype(np.uint16)
D1 = (5000 + 3 * X + Y).astype(np.uint16)


def padded_bytes(pixels, stride):
    bpp = pixels.dtype.itemsize
    row_bytes = pixels.shape[1] * bpp
    raw = pixels.astype(pixels.dtype.newbyteorder("<"), copy=False).tobytes()
    raw = np.frombuffer(raw, dtype=np.uint8).reshape(HEIGHT, row_bytes)
    buf = np.full((HEIGHT, stride), 0xAA, dtype=np.uint8)
    buf[:, :row_bytes] = raw
    return buf.tobytes()


def video_frame(profile, pixels, stride, bpp, frame_number, timestamp):
    f = rs.software_video_frame()
    f.pixels = pixels.tobytes() if stride == pixels.shape[1] * bpp else padded_bytes(pixels, stride)
    f.bpp = bpp
    f.stride = stride
    f.timestamp = timestamp
    f.frame_number = frame_number
    f.domain = rs.timestamp_domain.hardware_clock
    f.profile = profile.as_video_stream_profile()
    f.depth_units = 0.001
    return f


def read_depth_matrix(frame):
    vf = frame.as_video_frame()
    stride = vf.get_stride_in_bytes()
    arr = np.asarray(vf.get_data())
    if arr.dtype == np.uint16 and arr.shape == (vf.get_height(), vf.get_width()):
        return np.array(arr, copy=True), stride
    raw = np.array(arr, dtype=np.uint8, copy=True).reshape(-1)
    row_bytes = vf.get_width() * 2
    rows = np.stack([raw[y * stride:y * stride + row_bytes] for y in range(vf.get_height())])
    return rows.reshape(vf.get_height(), row_bytes).view("<u2").reshape(vf.get_height(), vf.get_width()), stride


def merge_pair(d0_stride, d1_stride, ir0=None, ir1=None, ir0_stride=None, ir1_stride=None, ir_fmt=rs.format.y8):
    has_ir = ir0 is not None
    ir_bpp = 1 if ir_fmt == rs.format.y8 else 2
    dev = rs.software_device()
    sensor = dev.add_sensor("Stereo Module")
    dev.create_matcher(rs.matchers.di if has_ir else rs.matchers.default)
    vs_d = rs.video_stream()
    vs_d.type, vs_d.index, vs_d.uid, vs_d.fmt, vs_d.bpp = rs.stream.depth, 0, 0, rs.format.z16, 2
    vs_d.width, vs_d.height, vs_d.fps = WIDTH, HEIGHT, 30
    dp = sensor.add_video_stream(vs_d)
    profiles = [dp]
    if has_ir:
        vs_ir = rs.video_stream()
        vs_ir.type, vs_ir.index, vs_ir.uid, vs_ir.fmt, vs_ir.bpp = rs.stream.infrared, 1, 1, ir_fmt, ir_bpp
        vs_ir.width, vs_ir.height, vs_ir.fps = WIDTH, HEIGHT, 30
        ip = sensor.add_video_stream(vs_ir)
        profiles.append(ip)

    sensor.open(profiles)
    sync = rs.syncer(64)
    sensor.start(sync)
    merge = rs.hdr_merge()
    try:
        for seq in range(4):
            ts = 1000.0 + seq * 33.0
            sensor.set_metadata(rs.frame_metadata_value.sequence_size, 2)
            sensor.set_metadata(rs.frame_metadata_value.sequence_id, seq % 2)
            sensor.set_metadata(rs.frame_metadata_value.frame_counter, 100 + seq)
            sensor.set_metadata(rs.frame_metadata_value.sensor_timestamp, int(ts))
            dd = D0 if seq % 2 == 0 else D1
            ds = d0_stride if seq % 2 == 0 else d1_stride
            sensor.on_video_frame(video_frame(dp, dd, ds, D_BPP, 100 + seq, ts))
            if has_ir:
                ii = ir0 if seq % 2 == 0 else ir1
                istride = ir0_stride if seq % 2 == 0 else ir1_stride
                sensor.on_video_frame(video_frame(ip, ii, istride, ir_bpp, 100 + seq, ts))
        try:
            sync.wait_for_frames(100)
        except RuntimeError:
            pass
        complete = []
        while True:
            cand = sync.poll_for_frames()
            if not cand:
                break
            cand_fs = cand.as_frameset()
            if cand_fs and cand_fs.size() == len(profiles) and cand_fs.get_depth_frame():
                complete.append(cand_fs)
        chosen = None
        for a in complete:
            for b in complete:
                if (a.get_depth_frame().get_frame_metadata(rs.frame_metadata_value.sequence_id) == 0
                        and b.get_depth_frame().get_frame_metadata(rs.frame_metadata_value.sequence_id) == 1
                        and a.get_depth_frame().get_frame_metadata(rs.frame_metadata_value.frame_counter) + 1
                        == b.get_depth_frame().get_frame_metadata(rs.frame_metadata_value.frame_counter)):
                    chosen = (a, b)
                    break
            if chosen:
                break
        if not chosen:
            raise AssertionError(f"no consecutive seq0/seq1 complete framesets found in {len(complete)} complete framesets")
        last_depth = None
        for seq, fs in enumerate(chosen):
            df = fs.get_depth_frame()
            expected_stride = d0_stride if seq == 0 else d1_stride
            assert df.get_stride_in_bytes() == expected_stride
            out = merge.process(fs)
            assert out
            out_fs = out.as_frameset()
            merged = out_fs.get_depth_frame() if out_fs else out.as_depth_frame()
            if seq == 1:
                last_depth = merged
        mat, stride = read_depth_matrix(last_depth)
        units = last_depth.get_units()
        return mat, stride, units
    finally:
        sensor.stop()
        sensor.close()


def ref_merge(ir0=None, ir_fmt=rs.format.y8):
    if ir0 is None:
        return np.where(D0 != 0, D0, D1).astype(np.uint16)
    lo, hi = (5, 250) if ir_fmt == rs.format.y8 else (20, 1003)
    valid = (ir0 > lo) & (ir0 < hi)
    return np.where(valid & (D0 != 0), D0, np.where(D1 != 0, D1, 0)).astype(np.uint16)


def check_merge(expected, got, stride, units, label):
    if not np.array_equal(got, expected):
        y, x = (int(v) for v in np.argwhere(got != expected)[0])
        pytest.fail(f"{label}: first=({y}, {x}) expected={int(expected[y, x])} actual={int(got[y, x])}")
    assert stride == D_PACKED, f"{label}: stride {stride} != {D_PACKED}"
    assert abs(units - 0.001) < 1e-7, f"{label}: units {units}"


@pytest.mark.parametrize("ir_fmt", [None, rs.format.y8, rs.format.y16], ids=["depth-only", "ir-y8", "ir-y16"])
def test_hdr_merge_packed_inputs(ir_fmt):
    if ir_fmt is None:
        result = merge_pair(D_PACKED, D_PACKED)
        expected = ref_merge()
    else:
        ir_bpp = 1 if ir_fmt == rs.format.y8 else 2
        dtype = np.uint8 if ir_bpp == 1 else np.uint16
        ir0 = np.full((HEIGHT, WIDTH), 128 if ir_bpp == 1 else 500, dtype=dtype)
        ir1 = ir0.copy()
        result = merge_pair(D_PACKED, D_PACKED, ir0=ir0, ir1=ir1, ir0_stride=WIDTH * ir_bpp,
                            ir1_stride=WIDTH * ir_bpp, ir_fmt=ir_fmt)
        expected = ref_merge(ir0=ir0, ir_fmt=ir_fmt)
    check_merge(expected, *result, f"packed {ir_fmt}")


@pytest.mark.parametrize("strides", [(D_PACKED + 1, D_PACKED + 1), (D_PACKED + 16, D_PACKED + 16),
                                     (D_PACKED + 1, D_PACKED + 16)], ids=["129", "144", "129-144"])
def test_hdr_merge_uses_padded_depth_rows(strides):
    result = merge_pair(strides[0], strides[1])
    check_merge(ref_merge(), *result, f"hdr_merge padded depth stride={strides[0]}")


IR8_0 = np.where((X + 2 * Y) % 3 == 0, 250, np.where(X % 2 == 0, 0, 128)).astype(np.uint8)
IR8_1 = np.full((HEIGHT, WIDTH), 128, dtype=np.uint8)


@pytest.mark.parametrize("depth_stride,ir_stride",
                         [(D_PACKED + 1, 81), (D_PACKED + 16, 96), (D_PACKED, 81), (D_PACKED, 96)],
                         ids=["both-129-81", "both-144-96", "ir-only-81", "ir-only-96"])
def test_hdr_merge_uses_padded_ir_y8_rows(depth_stride, ir_stride):
    result = merge_pair(depth_stride, depth_stride, ir0=IR8_0, ir1=IR8_1, ir0_stride=ir_stride,
                        ir1_stride=ir_stride, ir_fmt=rs.format.y8)
    check_merge(ref_merge(ir0=IR8_0, ir_fmt=rs.format.y8), *result, f"hdr_merge padded Y8 depth={depth_stride} ir={ir_stride}")


IR16_0 = np.where((X + Y) % 4 == 0, 1003, np.where(Y % 2 == 0, 10, 500)).astype(np.uint16)
IR16_1 = np.full((HEIGHT, WIDTH), 500, dtype=np.uint16)


@pytest.mark.parametrize("depth_stride,ir_stride",
                         [(D_PACKED, WIDTH * 2 + 1), (D_PACKED + 16, WIDTH * 2 + 1),
                          (D_PACKED + 1, WIDTH * 2 + 32)],
                         ids=["ir-only-129", "both-144-129", "both-129-160"])
def test_hdr_merge_uses_padded_ir_y16_rows(depth_stride, ir_stride):
    result = merge_pair(depth_stride, depth_stride, ir0=IR16_0, ir1=IR16_1, ir0_stride=ir_stride,
                        ir1_stride=ir_stride, ir_fmt=rs.format.y16)
    check_merge(ref_merge(ir0=IR16_0, ir_fmt=rs.format.y16), *result,
                f"hdr_merge padded Y16 depth={depth_stride} ir={ir_stride}")
