# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

"""Rasterize projected points without a camera or display."""

import numpy as np


def _nearest_points(pixel, z, pixel_count):
    """Return one point index per occupied pixel."""
    nearest = np.full(pixel_count, np.inf, dtype=z.dtype)
    np.minimum.at(nearest, pixel, z)
    candidates = np.flatnonzero(z == nearest[pixel])
    # Prefer the last input point on equal depth, independent of scatter order.
    winner = np.full(pixel_count, -1, dtype=np.intp)
    np.maximum.at(winner, pixel[candidates], candidates)
    return winner[winner >= 0]


def draw_points(out, projected, depths, texcoords, color, painter=True):
    """Draw the nearest point at each pixel, or use input order when painter is off."""
    height, width = out.shape[:2]
    x, y = projected.T
    # The projection marks clipped points with NaN. Reject them before
    # converting to integers, which could put them at the top left.
    visible = np.flatnonzero((x >= 0) & (x < width) & (y >= 0) & (y < height))
    if not visible.size:
        return
    cols = x[visible].astype(np.intp)
    rows = y[visible].astype(np.intp)
    if painter:
        keep = _nearest_points(rows * width + cols, depths[visible], height * width)
        visible = visible[keep]
        rows, cols = rows[keep], cols[keep]

    # Sample texture coordinates only for the surviving points.
    ch, cw = color.shape[:2]
    u, v = (texcoords[visible] * (cw, ch) + 0.5).astype(np.intp).T
    np.clip(u, 0, cw - 1, out=u)
    np.clip(v, 0, ch - 1, out=v)
    out[rows, cols] = color[v, u]
