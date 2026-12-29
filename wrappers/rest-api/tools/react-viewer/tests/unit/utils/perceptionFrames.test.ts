// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import { describe, it, expect } from 'vitest'
import type { Detection, Frame } from '@/api/frames'
import { asPicture, buildDeviceCloud, cloudColors, shownDetections } from '@/utils/perceptionFrames'
import { COLOR, LPCL, OG, PCL, PCL_15 } from '../../mocks/fixtures/perception'

const frame = (stream_type: string, format: string, pixels: ArrayBuffer, metadata = {}): Frame =>
  ({ header: { stream_type, format, metadata, frame_number: 1, timestamp: 0, timestamp_domain: '' }, pixels })

/** 2x1 labeled points: x, y, z of both, then their labels */
function labeled(points: number[], labels: number[]) {
  const bytes = new Uint8Array(26)
  bytes.set(new Uint8Array(new Float32Array(points).buffer))
  bytes.set(labels, 24)
  return frame('labeled_point_cloud', 'y8', bytes.buffer)
}

describe('Perception frames', () => {
  // 3 cells forward, 2 to the side; the rows go left
  const grid = frame('occupancy', 'y8', new Int8Array([0, -1, 100, 0, 37, -1]).buffer, { occupancy_grid_columns: 3, occupancy_grid_rows: 2 })

  it('draws the occupancy grid from above: forward up, left on the left', () => {
    const { header, pixels } = asPicture(grid, OG, '0C08')!
    expect(header).toMatchObject({ format: 'y8', width: 2, height: 3, stride: 2 })
    expect([...new Uint8Array(pixels)]).toEqual([0x80, 0, 0, 0x80, 0xff, 0xff])
  })

  it('reads past the header some firmware puts before its data', () => {
    const framed = (f: Frame, length: number, width: number, height: number): Frame => {
      const bytes = new Uint8Array(length + f.pixels.byteLength)
      bytes.set(new TextEncoder().encode('MAP1'))
      new Uint16Array(bytes.buffer).set([width, height], 10)
      bytes.set(new Uint8Array(f.pixels), length)
      return { header: { ...f.header, metadata: {} }, pixels: bytes.buffer }
    }
    expect(asPicture(framed(grid, 52, 3, 2), OG, '0C08')!.pixels).toEqual(asPicture(grid, OG, '0C08')!.pixels)
  })

  it('skips a frame it cannot read', () => {
    expect(asPicture(frame('occupancy', 'y8', new ArrayBuffer(6)), OG)).toBeUndefined()
    expect(buildDeviceCloud(frame('point_cloud', 'xyz32f', new ArrayBuffer(4)), { ...PCL, width: 2, height: 1 },
      new Float32Array(6), new Float32Array(6), new Float32Array(2))).toBe(0)
  })

  it('leaves the grid of a D585S as it lies', () => {
    const { header, pixels } = asPicture(grid, OG, '0B6B')!
    expect(header).toMatchObject({ width: 3, height: 2 })
    expect([...new Uint8Array(pixels)]).toEqual([0xff, 0x80, 0, 0xff, 0, 0x80])
  })

  it('colors labeled points by label, black without depth', () => {
    const f = labeled([1, 0, 0, 404, 404, 404], [3, 5])
    expect([...cloudColors(f, { ...LPCL, width: 2, height: 1 })]).toEqual([255, 255, 255, 0, 0, 0])
  })

  it('takes a cloud\'s size from the frame, as the SDK reads it, over the stream\'s', () => {
    const f = labeled([1, 0, 0, 404, 404, 404], [3, 5])
    expect(cloudColors({ ...f, header: { ...f.header, width: 2, height: 1 } }, LPCL)).toHaveLength(6)
  })

  it('colors points by their own color, and by depth when they have none', () => {
    const own = new ArrayBuffer(32)
    new Float32Array(own).set([0, 0, 1, 0, 0, 0, 2])
    new Uint8Array(own).set([10, 20, 30, 255], 12) // b, g, r, a
    expect([...cloudColors(frame('point_cloud', 'xyzrgb32f', own), { ...PCL_15, width: 2, height: 1 })]).toEqual([30, 20, 10, 0, 0, 0])

    const depths = new Float32Array([0, 0, 1, 0, 0, 2, NaN, NaN, NaN, 0, 0, 2])
    const rgb = [...cloudColors(frame('point_cloud', 'xyz32f', depths.buffer), { ...PCL, width: 4, height: 1 })]
    expect(rgb.slice(3, 6)).toEqual([50, 0, 0]) // the farthest
    expect(rgb.slice(6, 9)).toEqual([0, 0, 0])
    expect(rgb.slice(0, 3)).not.toEqual(rgb.slice(3, 6))
  })

  it('moves a labeled cloud to the depth camera, in three.js axes', () => {
    const positions = new Float32Array(6), valid = new Float32Array(2)
    // x forward, y left, z up (the mapping frame) to x right, y down, z forward; column-major
    const toDepth = { rotation: [0, 0, 1, -1, 0, 0, 0, -1, 0], translation: [0, 0, 0.5] }
    const n = buildDeviceCloud(labeled([2, 0.25, 1, 404, 404, 404], [3, 5]), { ...LPCL, width: 2, height: 1 },
      positions, new Float32Array(6), valid, toDepth)
    expect(n).toBe(1)
    expect([...positions.slice(0, 3)]).toEqual([-0.25, 1, -2.5])
    expect([...valid]).toEqual([1, 0])
  })

  it('leaves other frames as they are', () => {
    const f = frame('color', 'yuyv', new ArrayBuffer(4))
    expect(asPicture(f, COLOR)).toBe(f)
  })

  it('boxes the sure detections, one per object', () => {
    const d = (score: number, x: number, class_id = 0): Detection =>
      ({ class_id, score, top_left_x: x, top_left_y: 0, bottom_right_x: x + 100, bottom_right_y: 100, depth: 1 })
    expect(shownDetections([d(60, 5), d(90, 0), d(80, 5, 1), d(70, 90), d(44, 500)]).map(s => s.score)).toEqual([90, 80, 70])
  })
})
