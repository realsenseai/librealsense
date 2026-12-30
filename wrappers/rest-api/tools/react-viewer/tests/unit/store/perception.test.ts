import { describe, it, expect, beforeEach, vi } from 'vitest'
import { http, HttpResponse } from 'msw'
import { server } from '../../mocks/server'
import { useAppStore } from '@/store'
import { applyToStream } from '@/utils/streamSelection'
import { streamBlocker } from '@/utils/perception'
import type { DeviceState, SupportedStreamProfile } from '@/api/types'
import { resetStore } from '../../utils/test-utils'
import { COLOR, DEPTH, OD, OG, PCL, PCL_15, perceptionDevice, perceptionSensor } from '../../mocks/fixtures/perception'

const ID = 'test-device-1'
let calls: string[]

/** Loads the device and records the Perception sensor's calls, each as "step:streams" */
function load(ds: DeviceState) {
  useAppStore.setState({ deviceStates: { [ID]: ds } })
  calls = []
  server.use(http.post('/api/v1/devices/:deviceId/sensors/:sensorIndex/:step', async ({ params, request }) => {
    const body = await request.text()
    const streams = body ? (JSON.parse(body) as SupportedStreamProfile[]).map(p => p.stream_type) : []
    calls.push([`${params.sensorIndex}/${params.step}`, ...streams].join(' '))
    return HttpResponse.json(null)
  }))
}
const device = () => useAppStore.getState().deviceStates[ID]
const enabled = () => device().streamConfigs.filter(c => c.sensor_index === 2 && c.enable).map(c => c.stream_type)
const toggle = (stream: string, on: boolean) => useAppStore.getState().setPerceptionStream(
  ID, device().streamConfigs.find(c => c.stream_type === stream)!, on)

describe('Perception streams', () => {
  beforeEach(() => resetStore())

  it('starts with the first stream selected, each at 30 fps, where the SDK has no defaults', async () => {
    const ds = perceptionDevice()
    const profiles = [OD, { ...OG, default: false }, PCL_15, PCL]
    server.use(
      http.get('/api/v1/devices/', () => HttpResponse.json([ds.device.info])),
      http.get('/api/v1/devices/:deviceId/sensors/', () => HttpResponse.json([{ ...perceptionSensor, stream_profiles: profiles }])))
    await useAppStore.getState().fetchDevices()
    await vi.waitFor(() => expect(device()?.streamConfigs).toHaveLength(3))
    expect(device().streamConfigs.map(c => c.stream_type)).toEqual(['occupancy', 'point_cloud', 'object_detection']) // the legacy order
    expect(enabled()).toEqual(['object_detection'])
    expect(device().streamConfigs.map(c => c.framerate)).toEqual([30, 30, 30])
  })

  it('only selects while the sensor is stopped, one mapping stream at a time', async () => {
    load(perceptionDevice())
    await toggle('object_detection', true)
    await toggle('occupancy', true)
    await toggle('labeled_point_cloud', true)
    expect(enabled()).toEqual(['object_detection', 'labeled_point_cloud'])
    expect(calls).toEqual([])
  })

  it('adds a stream to the running sensor and closes only the one turned off', async () => {
    load(perceptionDevice({ 1: [COLOR], 2: [OG] }))
    await toggle('object_detection', true)
    await toggle('occupancy', false)
    expect(calls).toEqual(['2/open object_detection', '2/close occupancy'])
    expect(enabled()).toEqual(['object_detection'])
  })

  it('switches mapping streams next to another stream without stopping the sensor', async () => {
    load(perceptionDevice({ 1: [COLOR], 2: [OD, OG] }))
    await toggle('labeled_point_cloud', true)
    expect(calls).toEqual(['2/close occupancy', '2/open labeled_point_cloud'])
  })

  it('starts the sensor again when the switch closed its last stream', async () => {
    load(perceptionDevice({ 2: [OG] }))
    await toggle('labeled_point_cloud', true)
    expect(calls).toEqual(['2/close occupancy', '2/open labeled_point_cloud', '2/start'])
  })

  it('stops the sensor with its last stream', async () => {
    load(perceptionDevice({ 2: [OG] }))
    await toggle('occupancy', false)
    expect(calls).toEqual(['2/stop', '2/close'])
    expect(device().sensorStreamingStatus[2].is_streaming).toBe(false)
    expect(enabled()).toEqual([])
  })

  it("shows the camera's refusal and keeps what runs", async () => {
    load(perceptionDevice({ 1: [COLOR], 2: [OG] }))
    server.use(
      http.post('/api/v1/devices/:deviceId/sensors/2/open', () => HttpResponse.json({ detail: 'refused' }, { status: 400 })),
      http.get('/api/v1/devices/:deviceId/sensors/', () => HttpResponse.json([{ ...perceptionSensor, active_streams: [OG] }])))
    await toggle('object_detection', true)
    expect(device().sensorStreamingStatus[2]).toMatchObject({ is_streaming: true, error: 'refused' })
    expect(enabled()).toEqual(['occupancy'])
  })

  it('stops object detection with Color, and leaves the other streams', async () => {
    load(perceptionDevice({ 1: [COLOR], 2: [OD, OG] }))
    await useAppStore.getState().stopSensorStreaming(ID, 1)
    expect(calls).toEqual(['1/stop', '1/close', '2/close object_detection'])
  })

  it('stops the whole sensor with Color over DDS, where no stream can leave it', async () => {
    load(perceptionDevice({ 1: [COLOR], 2: [OD, OG] }, { connection_type: 'DDS' }))
    await useAppStore.getState().stopSensorStreaming(ID, 1)
    expect(calls).toEqual(['1/stop', '1/close', '2/stop', '2/close'])
  })

  it('holds the switches while a change is in flight', async () => {
    load(perceptionDevice({ 1: [COLOR], 2: [OG] }))
    const change = toggle('object_detection', true)
    expect(device().sensorStreamingStatus[2].pendingOp).toBe('changing')
    await change
    expect(device().sensorStreamingStatus[2].pendingOp).toBeNull()
  })

  it("moves a stopped module's selection to the profile the camera runs for a Perception stream", async () => {
    load(perceptionDevice({ 2: [OG] }))
    server.use(http.get('/api/v1/devices/:deviceId/sensors/:sensorIndex/camera_active_streams', ({ params }) =>
      HttpResponse.json(params.sensorIndex === '0' ? [DEPTH] : [])))
    useAppStore.getState().watchCameraStreams(ID)
    await vi.waitFor(() => expect(device().cameraStreams?.[0]).toEqual([DEPTH]))
    expect(device().streamConfigs[0]).toMatchObject({ resolution: { width: 1280, height: 720 }, enable: false })
  })

  it('moves the formats of a stopped module to ones it has at the resolution the camera runs', async () => {
    const ds = perceptionDevice({ 2: [OG] })
    const ir = (format: string, width: number, height: number) => ({ ...DEPTH, stream_type: 'infrared', stream_index: 1, stream_name: 'Infrared 1', format, width, height })
    ds.sensors[0].stream_profiles.push(ir('y16', 848, 480), ir('y8', 1280, 720))
    ds.streamConfigs[0].enable = true
    ds.streamConfigs.push({ ...ds.streamConfigs[0], stream_type: 'infrared', stream_name: 'Infrared 1', format: 'y16' })
    load(ds)
    server.use(http.get('/api/v1/devices/:deviceId/sensors/:sensorIndex/camera_active_streams', ({ params }) =>
      HttpResponse.json(params.sensorIndex === '0' ? [DEPTH] : [])))
    useAppStore.getState().watchCameraStreams(ID)
    await vi.waitFor(() => expect(device().cameraStreams?.[0]).toEqual([DEPTH]))
    expect(device().streamConfigs.find(c => c.stream_name === 'Infrared 1'))
      .toMatchObject({ format: 'y8', resolution: { width: 1280, height: 720 }, enable: true })
  })

  it('leaves nothing behind when the camera is gone by the time its start fails', async () => {
    const ds = perceptionDevice()
    ds.streamConfigs[1].enable = true
    load(ds)
    server.use(http.post('/api/v1/devices/:deviceId/sensors/:sensorIndex/open', () => {
      useAppStore.setState({ deviceStates: {} })
      return HttpResponse.json({ detail: 'gone' }, { status: 404 })
    }))
    await useAppStore.getState().startSensorStreaming(ID, 1)
    expect(useAppStore.getState().deviceStates).toEqual({})
  })

  it('says what blocks a stream', () => {
    const infrared = { ...DEPTH, stream_type: 'infrared', stream_name: 'Infrared' }
    expect(streamBlocker(perceptionDevice(), 'object_detection')).toMatch(/needs a Color stream/)
    expect(streamBlocker(perceptionDevice({ 1: [COLOR] }), 'object_detection')).toBeUndefined()
    expect(streamBlocker(perceptionDevice({ 0: [infrared] }, { connection_type: 'GMSL' }), 'occupancy')).toMatch(/Stop the Infrared/)
    expect(streamBlocker(perceptionDevice({ 0: [infrared] }), 'occupancy')).toBeUndefined()
  })

  it('keeps the changed part of a profile and moves the rest to one the stream has', () => {
    const pcl = perceptionDevice().streamConfigs.find(c => c.stream_type === 'point_cloud')!
    expect(applyToStream([PCL, PCL_15], pcl, { framerate: 15 }))
      .toMatchObject({ format: PCL_15.format, resolution: { width: 1280, height: 720 }, framerate: 15 })
  })
})
