// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import type { DeviceState, OptionInfo, SensorInfo, StreamConfig } from '../api/types'
import { runningProfiles } from '../api/types'

/** The streams that are 3D points, one per pixel of their profile */
export const CLOUD_STREAMS = ['point_cloud', 'labeled_point_cloud']

/** Streams that run one at a time: turning one on turns the others off (legacy exclusive_streams) */
export const EXCLUSIVE_STREAMS = ['occupancy', ...CLOUD_STREAMS]

/** Still maturing, as the legacy viewer's is_beta_stream */
export const BETA_STREAMS = [...EXCLUSIVE_STREAMS, 'segmentation', 'object_detection', 'custom_nn', 'pose']

/** A stream's title, as the legacy viewer's viewer_stream_name */
export const streamTitle = (name: string) =>
  ({ 'Labeled Point Cloud': 'Labeled PCL', Occupancy: 'Occupancy Grid' } as Record<string, string>)[name] ?? name

/** An option's label inside its stream's section: without the stream's title or name, as the legacy viewer's name_in_section */
export function labelInStream(option: OptionInfo, stream: StreamConfig): string {
  const prefix = [streamTitle(stream.stream_name), stream.stream_name].find(name => option.name.startsWith(`${name} `))
  return prefix ? option.name.slice(prefix.length + 1) : option.name
}

/** The SDK's name for its Perception sensor, whose streams come and go one by one */
export const isPerception = (sensor: SensorInfo) => sensor.name === 'Perception'

/** Whether its streams can join and leave it while it runs: not over DDS */
export const addsStreams = (ds: DeviceState) => ds.device.info.connection_type !== 'DDS'

/** Whether any sensor of the device streams it */
export const isStreamActive = (ds: DeviceState, streamType: string) =>
  runningProfiles(ds).some(p => p.stream_type === streamType)

/** Why a Perception stream can't start now, as the legacy viewer's stream_blocker; undefined if it can */
export function streamBlocker(ds: DeviceState, stream: string): string | undefined {
  if (stream === 'object_detection' && !isStreamActive(ds, 'color')) {
    return 'Object detection needs a Color stream running'
  }
  if (ds.device.info.connection_type === 'GMSL' && isStreamActive(ds, 'infrared')) {
    return 'Stop the Infrared streams before starting perception (they share the GMSL IR channel)'
  }
}
