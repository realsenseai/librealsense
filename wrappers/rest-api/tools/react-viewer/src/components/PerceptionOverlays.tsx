// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import { useEffect, useState } from 'react'
import type { Detection } from '../api/frames'
import type { SupportedStreamProfile } from '../api/types'
import { useFrameStream } from '../api/useFrameStream'
import { LABEL_LEGEND, shownDetections } from '../utils/perceptionFrames'

const DETECTIONS_MS = 200 // without a new frame the boxes go, as in the legacy viewer

/** The boxes of the camera's object detection over its color picture, each with its distance when the camera gives one */
export function DetectionBoxes({ deviceId, profile, color }: { deviceId: string; profile: SupportedStreamProfile; color: SupportedStreamProfile }) {
  const [detections, setDetections] = useState<Detection[]>([])
  useFrameStream(deviceId, profile, false, (frame) => setDetections(shownDetections(frame.header.detections ?? [])))
  useEffect(() => {
    if (!detections.length) return
    const timer = setTimeout(() => setDetections([]), DETECTIONS_MS)
    return () => clearTimeout(timer)
  }, [detections])
  const font = color.height / 30
  return (
    // Scaled and letterboxed as the picture below it
    <svg className="absolute inset-0 w-full h-full pointer-events-none" viewBox={`0 0 ${color.width} ${color.height}`}>
      {detections.map((d, i) => (
        <g key={i} data-testid="detection">
          <rect x={d.top_left_x} y={d.top_left_y} width={d.bottom_right_x - d.top_left_x} height={d.bottom_right_y - d.top_left_y}
            fill="none" stroke="#00bf00" strokeWidth={2} vectorEffect="non-scaling-stroke" />
          {d.depth > 0 && (
            <text x={d.top_left_x + font / 3} y={d.top_left_y + font * 1.1} fontSize={font} fill="white"
              stroke="black" strokeWidth={font / 6} paintOrder="stroke">
              {+d.depth.toPrecision(2)} m
            </text>
          )}
        </g>
      ))}
    </svg>
  )
}

/** What the colors of a labeled point cloud mean */
export function LabelLegend({ className }: { className: string }) {
  return (
    <div className={`absolute px-2 py-1 rounded bg-black/60 text-[11px] text-white pointer-events-none ${className}`}>
      {LABEL_LEGEND.map(([name, rgb]) => (
        <div key={name} className="flex items-center gap-1.5">
          <span className="w-2.5 h-2.5" style={{ background: `rgb(${rgb})` }} />
          {name}
        </div>
      ))}
    </div>
  )
}
