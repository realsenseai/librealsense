// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

// What the camera's own perception frames look like, as the legacy viewer draws them (common/rendering.cpp, viewer.cpp)
import type { Detection, Frame } from '../api/frames'
import type { Extrinsics, SupportedStreamProfile } from '../api/types'
import { CLOUD_STREAMS } from './perception'
import { MESH, MESH_MAX_DELTA, NO_POINT, POINT } from './pointCloud'

type RGB = [number, number, number]
const ORANGE: RGB = [255, 166, 51], PINK: RGB = [255, 191, 204]
// By rs2_point_cloud_label
const LABEL_COLORS: RGB[] = [
  ORANGE, ORANGE, ORANGE, [255, 255, 255], [0, 255, 0], [0, 255, 255], [0, 0, 255], ORANGE, [128, 128, 128], [51, 26, 51],
  PINK, PINK, PINK,
]
export const LABEL_LEGEND: [string, RGB][] = [
  ['Ground', LABEL_COLORS[3]], ['Obstacle', PINK], ['Overhead', LABEL_COLORS[5]], ['Unknown / invalid', ORANGE],
]

// What the camera writes for a labeled point without depth, on every axis, and where its depth saturates (meters)
const NO_LABELED_POINT = 404
const SATURATED = 65.5

/** Whether a "MAP1" header, with the width and height at bytes 20 and 22, is before a grid's data: some firmware sends one */
const hasHeader = (pixels: ArrayBuffer) => pixels.byteLength > 24 && new DataView(pixels).getUint32(0, true) === 0x3150414d
const GRID_HEADER = 52

/** x of point i is at i * step; y and z follow, and after all points their labels. Undefined if the frame is short of points */
function pointsOf({ header, pixels }: Frame, count: number) {
  const labeled = header.stream_type === 'labeled_point_cloud'
  const step = header.format === 'xyzrgb32f' ? 4 : 3
  if (pixels.byteLength < count * (labeled ? 13 : step * 4)) return
  const xyz = new Float32Array(pixels, 0, count * step)
  const labels = labeled ? new Uint8Array(pixels, count * 12, count) : undefined
  const isPoint = (o: number) => {
    const x = xyz[o], y = xyz[o + 1], z = xyz[o + 2]
    if (!Number.isFinite(x + y + z)) return false
    return labeled
      ? x !== NO_LABELED_POINT && y !== NO_LABELED_POINT && z !== NO_LABELED_POINT && x * x + y * y + z * z < SATURATED ** 2
      : z > 0
  }
  return { xyz, labels, step, isPoint }
}

const JET: RGB[] = [[0, 0, 255], [0, 255, 255], [255, 255, 0], [255, 0, 0], [50, 0, 0]]

/** The color of every depth in mm: the SDK colorizer's default, Jet over the equalized histogram */
function jetTable(depths: Uint16Array): Uint8Array {
  const table = new Uint8Array(65536 * 3)
  const histogram = new Uint32Array(65536)
  for (const d of depths) histogram[d]++
  const total = depths.length - histogram[0]
  for (let d = 1, below = 0; d < 65536 && below < total; d++) {
    below += histogram[d]
    const at = below / total * (JET.length - 1)
    const i = Math.min(Math.floor(at), JET.length - 2)
    for (let c = 0; c < 3; c++) table[d * 3 + c] = JET[i][c] + (JET[i + 1][c] - JET[i][c]) * (at - i)
  }
  return table
}

// The 2D tile and the 3D view show the same frame
const colorsOf = new WeakMap<Frame, Uint8Array>()

/** Each point's RGB: its label's, its own, or its depth's; black where there is none */
export function cloudColors(frame: Frame, profile: SupportedStreamProfile): Uint8Array {
  const rgb = colorsOf.get(frame) ?? computeColors(frame, profile)
  colorsOf.set(frame, rgb)
  return rgb
}

/** A cloud's size, as the SDK reads it from the frame; else the stream's */
export const cloudSize = ({ header }: Frame, profile: SupportedStreamProfile) =>
  ({ width: header.width ?? profile.width, height: header.height ?? profile.height })

function computeColors(frame: Frame, profile: SupportedStreamProfile): Uint8Array {
  const { width, height } = cloudSize(frame, profile)
  const count = width * height
  const rgb = new Uint8Array(count * 3)
  const points = pointsOf(frame, count)
  if (!points) return rgb
  const { xyz, labels, step, isPoint } = points
  if (labels) {
    for (let i = 0; i < count; i++) if (isPoint(i * step)) rgb.set(LABEL_COLORS[labels[i]] ?? [255, 255, 255], i * 3)
    return rgb
  }
  if (step === 4) { // b, g, r, a after each point; a = 0 is no color
    const bytes = new Uint8Array(frame.pixels)
    let colored = false
    for (let i = 0, b = 12; i < count; i++, b += 16) {
      if (!bytes[b + 3]) continue
      colored = true
      rgb[i * 3] = bytes[b + 2]
      rgb[i * 3 + 1] = bytes[b + 1]
      rgb[i * 3 + 2] = bytes[b]
    }
    if (colored) return rgb
  }
  const depths = new Uint16Array(count)
  for (let i = 0; i < count; i++) if (isPoint(i * step)) depths[i] = Math.min(xyz[i * step + 2] * 1000 + 0.5, 65535)
  const table = jetTable(depths)
  for (let i = 0; i < count; i++) for (let c = 0; c < 3; c++) rgb[i * 3 + c] = table[depths[i] * 3 + c]
  return rgb
}

/**
 * Writes the frame's points as buildCloud does, moved by `toDepth` (a labeled cloud is in the mapping frame).
 * Returns the number of points.
 */
export function buildDeviceCloud(frame: Frame, profile: SupportedStreamProfile, positions: Float32Array, colors: Float32Array,
  valid: Float32Array, toDepth?: Extrinsics): number {
  const { width, height } = cloudSize(frame, profile)
  const count = width * height
  const points = pointsOf(frame, count)
  if (!points) return valid.fill(NO_POINT), 0
  const { xyz, step, isPoint } = points
  const rgb = cloudColors(frame, profile)
  const [r0, r1, r2, r3, r4, r5, r6, r7, r8] = toDepth?.rotation ?? [1, 0, 0, 0, 1, 0, 0, 0, 1]
  const [t0, t1, t2] = toDepth?.translation ?? [0, 0, 0]
  let n = 0
  for (let i = 0, o = 0, p = 0; i < count; i++, o += step, p += 3) {
    if (!isPoint(o)) {
      valid[i] = NO_POINT
      positions[p + 2] = 0
      continue
    }
    const x = xyz[o], y = xyz[o + 1], z = xyz[o + 2]
    positions[p] = r0 * x + r3 * y + r6 * z + t0
    positions[p + 1] = -(r1 * x + r4 * y + r7 * z + t1)
    positions[p + 2] = -(r2 * x + r5 * y + r8 * z + t2)
    for (let c = 0; c < 3; c++) colors[p + c] = rgb[p + c] / 255
    valid[i] = MESH
    n++
  }
  for (let i = 0; i < count; i++) { // no mesh over the edges of objects, as buildCloud
    if (valid[i] === NO_POINT) continue
    const u = i % width
    const z = positions[i * 3 + 2]
    const far = (j: number) => Math.abs(positions[j * 3 + 2] - z) > Math.abs(z) * MESH_MAX_DELTA
    if ((u > 0 && far(i - 1)) || (u < width - 1 && far(i + 1)) || (i >= width && far(i - width)) || (i < count - width && far(i + width))) {
      valid[i] = POINT
    }
  }
  return n
}

/** Whether the camera's occupancy grid has forward along its rows: all but the D585S and the legacy D585 */
const gridIsForwardFirst = (productId?: string) => productId !== '0B6B' && productId !== '0B6A'

/** The occupancy grid from above, forward up and left on the left: free white, occupied black, unknown gray. Undefined if its size is unknown */
function occupancyPicture(frame: Frame, forwardFirst: boolean): Frame | undefined {
  const { header: { metadata }, pixels } = frame
  const framed = hasHeader(pixels)
  const size = new DataView(pixels)
  const cols = framed ? size.getUint16(20, true) : metadata.occupancy_grid_columns
  const rows = framed ? size.getUint16(22, true) : metadata.occupancy_grid_rows
  const cells = new Int8Array(pixels, framed ? GRID_HEADER : 0)
  if (!(cols * rows > 0 && cells.length >= cols * rows)) return
  const [width, height] = forwardFirst ? [rows, cols] : [cols, rows]
  const gray = new Uint8Array(width * height)
  for (let y = 0, i = 0; y < height; y++) {
    for (let x = 0; x < width; x++, i++) {
      const cell = cells[forwardFirst ? (rows - 1 - x) * cols + cols - 1 - y : i]
      gray[i] = cell < 0 ? 0x80 : cell === 0 ? 0xff : 0
    }
  }
  return { header: { ...frame.header, width, height, stride: width, bpp: 1 }, pixels: gray.buffer }
}

/** The frame as a picture the renderer draws: a perception frame turned into one, any other as it is. Undefined if it can't be read */
export function asPicture(frame: Frame, profile: SupportedStreamProfile, productId?: string): Frame | undefined {
  if (profile.stream_type === 'occupancy') return occupancyPicture(frame, gridIsForwardFirst(productId))
  if (!CLOUD_STREAMS.includes(profile.stream_type)) return frame
  const { width, height } = cloudSize(frame, profile)
  return { header: { ...frame.header, format: 'rgb8', width, height, stride: width * 3, bpp: 3 },
           pixels: cloudColors(frame, profile).buffer as ArrayBuffer }
}

/** The shape of the picture asPicture makes */
export const pictureAspect = ({ stream_type, width, height }: SupportedStreamProfile, productId?: string) =>
  !width || !height ? 4 / 3 : stream_type === 'occupancy' && gridIsForwardFirst(productId) ? height / width : width / height

const MIN_SCORE = 45
const MAX_OVERLAP = 0.55 // of two boxes' union

/** The detections worth a box: sure enough, and the best of those of one class that overlap */
export function shownDetections(detections: Detection[]): Detection[] {
  const area = (d: Detection) => (d.bottom_right_x - d.top_left_x) * (d.bottom_right_y - d.top_left_y)
  const shown: Detection[] = []
  for (const d of detections.filter(d => d.score >= MIN_SCORE).sort((a, b) => b.score - a.score)) {
    const overlaps = shown.some(s => {
      const w = Math.min(s.bottom_right_x, d.bottom_right_x) - Math.max(s.top_left_x, d.top_left_x)
      const h = Math.min(s.bottom_right_y, d.bottom_right_y) - Math.max(s.top_left_y, d.top_left_y)
      const common = Math.max(w, 0) * Math.max(h, 0)
      return s.class_id === d.class_id && common > MAX_OVERLAP * (area(s) + area(d) - common)
    })
    if (!overlaps) shown.push(d)
  }
  return shown
}
