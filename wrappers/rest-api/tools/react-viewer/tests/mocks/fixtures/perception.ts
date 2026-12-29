import type { DeviceState, SensorInfo, SupportedStreamProfile } from '@/api/types'
import { createMockDevice, createMockDeviceState, createMockOption, createMockSensor, streamName } from '../../utils/test-utils'

const row = (stream_type: string, format: string, width: number, height: number, fps: number, isDefault = false, unique_id = 0): SupportedStreamProfile =>
  ({ stream_type, stream_index: 0, format, width, height, fps, default: isDefault, unique_id, stream_name: streamName(stream_type) })

export const OD = row('object_detection', 'y8', 2347, 1, 30, false, 4)
export const OG = row('occupancy', 'y8', 320, 256, 30, true, 1)
export const LPCL = row('labeled_point_cloud', 'y8', 640, 360, 30, false, 2)
export const PCL = row('point_cloud', 'xyz32f', 640, 480, 30, false, 3)
export const PCL_15 = row('point_cloud', 'xyzrgb32f', 1280, 720, 15, false, 3)
export const COLOR = row('color', 'yuyv', 1280, 720, 30, true)
export const DEPTH = row('depth', 'z16', 1280, 720, 30)

export const perceptionSensor: SensorInfo = createMockSensor({
  sensor_index: 2, name: 'Perception', stream_profiles: [OD, OG, LPCL, PCL, PCL_15],
})

/** A D585: Stereo Module 0, RGB Camera 1, Perception 2, each streaming what is given */
export function perceptionDevice(running: Record<number, SupportedStreamProfile[]> = {}, info: Record<string, string> = {}): DeviceState {
  const device = createMockDevice({ info: { name: 'RealSense D585', product_line: 'D500', connection_type: 'USB', ...info } })
  const sensors = [
    createMockSensor({ stream_profiles: [row('depth', 'z16', 848, 480, 30, true), DEPTH] }),
    createMockSensor({ sensor_index: 1, name: 'RGB Camera', stream_profiles: [COLOR] }),
    perceptionSensor,
  ]
  return createMockDeviceState(device, {
    sensors,
    streamConfigs: sensors.flatMap(s => [...new Map(s.stream_profiles.map(p => [p.stream_type, p])).keys()].map((stream) => {
      const p = running[s.sensor_index]?.find(p => p.stream_type === stream) ?? s.stream_profiles.find(p => p.stream_type === stream)!
      return { sensor_index: s.sensor_index, stream_type: stream, stream_name: p.stream_name, format: p.format, framerate: p.fps,
        resolution: { width: p.width, height: p.height }, enable: !!running[s.sensor_index]?.includes(p) }
    })),
    sensorStreamingStatus: Object.fromEntries(Object.entries(running).map(([i, profiles]) =>
      [i, { sensor_index: Number(i), is_streaming: true, profiles }])),
    controls: { 'sensors/2/options': { section: 'Controls', sensorIndex: 2, name: '', options: [
      createMockOption({ option_id: 'object_detection_distance', stream: 'object_detection' }),
      createMockOption({ option_id: 'occupancy_grid_segmentation', stream: 'occupancy' }),
      createMockOption({ option_id: 'global_time_enabled', stream: 'any' }),
    ] } },
  })
}
