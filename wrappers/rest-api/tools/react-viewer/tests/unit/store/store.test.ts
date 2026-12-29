import { describe, it, expect, vi, beforeEach, afterEach } from 'vitest'
import { http, HttpResponse } from 'msw'
import { server } from '../../mocks/server'
import { useAppStore } from '@/store'
import { versionStatus, isStreaming, type OptionMap, type StreamConfig, type SupportedStreamProfile } from '@/api/types'
import { resetStore, createMockDevice, createMockDeviceState, createMockSensor, createMockOption, createMockStreamConfig, streamName } from '../../utils/test-utils'
import { mockDevice } from '../../mocks/fixtures/devices'
import { mockDepthSensorProfiles, mockSensors } from '../../mocks/fixtures/sensors'

// A device with one sensor streaming
const STREAMING = { sensorStreamingStatus: { 0: { sensor_index: 0, is_streaming: true } } }

describe('AppStore', () => {
  beforeEach(() => {
    resetStore()
  })

  describe('Firmware recommendation across enumeration', () => {
    // The device-list endpoint never consults the online versions DB, so it reports
    // neither a recommendation nor a status for any device.
    function enumerateWith(firmwareVersion: string) {
      const device = createMockDevice({
        device_id: 'fw-1',
        info: { serial_number: 'fw-1', firmware_version: firmwareVersion },
      })
      server.use(http.get('/api/v1/devices/', () => HttpResponse.json([device.info])))
      return device
    }

    it('keeps a learned recommendation when the device list re-enumerates', async () => {
      const device = enumerateWith('5.17.0.10')
      useAppStore.setState({
        devices: [device],
        deviceStates: {
          'fw-1': createMockDeviceState(device, { firmware: { recommended: '5.17.3.10' } }),
        },
      })

      await useAppStore.getState().fetchDevices()

      expect(useAppStore.getState().deviceStates['fw-1'].firmware?.recommended).toBe('5.17.3.10')
    })

    it('the verdict follows the installed version without being recomputed', async () => {
      expect(versionStatus('5.17.0.10', '5.17.3.10')).toBe('outdated')
      expect(versionStatus('5.17.3.10', '5.17.3.10')).toBe('up_to_date')
      expect(versionStatus('5.17.3.25', '5.17.3.10')).toBe('up_to_date')
      expect(versionStatus(undefined, '5.17.3.10')).toBe('unknown')
      expect(versionStatus('5.17.3.10', undefined)).toBe('unknown')
    })
  })

  describe('Initial State', () => {
    it('starts with default values', () => {
      const state = useAppStore.getState()
      
      expect(state.connection).toBe('starting')
      expect(state.devices).toEqual([])
      expect(state.deviceStates).toEqual({})
      expect(state.isLoadingDevices).toBe(false)
      expect(state.error).toBeNull()
    })

    it('starts in 2d view mode', () => {
      const state = useAppStore.getState()

      expect(state.viewMode).toBe('2d')
    })

    it('starts with chat closed', () => {
      const state = useAppStore.getState()
      
      expect(state.isChatOpen).toBe(false)
      expect(state.isChatAvailable).toBe(false)
      expect(state.chatMessages).toEqual([])
    })
  })

  describe('Connection State', () => {
    it('sets connection state', () => {
      useAppStore.getState().setConnected(true)
      
      expect(useAppStore.getState().connection).toBe('connected')
      
      useAppStore.getState().setConnected(false)
      
      expect(useAppStore.getState().connection).toBe('reconnecting')
    })

    it('keeps the last known server health when reading it fails', async () => {
      const health = { sdk_version: '2.59.2.11152', warnings: ['Debug SDK build'] }
      server.use(http.get('/api/v1/health', () => HttpResponse.json(health)))
      await useAppStore.getState().fetchHealth()
      expect(useAppStore.getState().health).toEqual(health)

      server.use(http.get('/api/v1/health', () => HttpResponse.error()))
      await useAppStore.getState().fetchHealth()
      expect(useAppStore.getState().health).toEqual(health)
    })
  })

  describe('View Mode', () => {
    it('switches to 3d', () => {
      useAppStore.getState().setViewMode('3d')

      expect(useAppStore.getState().viewMode).toBe('3d')
    })

    it('switches back to 2d', () => {
      useAppStore.getState().setViewMode('3d')
      useAppStore.getState().setViewMode('2d')

      expect(useAppStore.getState().viewMode).toBe('2d')
    })
  })

  describe('Error Handling', () => {
    it('sets error message', () => {
      useAppStore.getState().setError('Something went wrong')
      
      expect(useAppStore.getState().error).toBe('Something went wrong')
    })

    it('clears error message', () => {
      useAppStore.getState().setError('Error')
      useAppStore.getState().clearError()
      
      expect(useAppStore.getState().error).toBeNull()
    })
  })

  describe('Chat State', () => {
    it('toggles chat open/closed', () => {
      expect(useAppStore.getState().isChatOpen).toBe(false)
      
      useAppStore.getState().toggleChat()
      expect(useAppStore.getState().isChatOpen).toBe(true)
      
      useAppStore.getState().toggleChat()
      expect(useAppStore.getState().isChatOpen).toBe(false)
    })

    it('clears chat messages', () => {
      useAppStore.setState({
        chatMessages: [
          { id: '1', role: 'user', content: 'Hello' },
          { id: '2', role: 'assistant', content: 'Hi' },
        ],
      })
      
      useAppStore.getState().clearChat()
      
      expect(useAppStore.getState().chatMessages).toEqual([])
    })

    it('sets an option the chatbot names by its label through its ID', async () => {
      const key = 'sensors/0/options'
      const option = createMockOption({ option_id: 'laser_power', current_value: 150 })
      useAppStore.setState({
        deviceStates: { [mockDevice.device_id]: createMockDeviceState(mockDevice, {
          sensors: [createMockSensor()],
          controls: { [key]: { section: 'Controls', name: '', options: [option] } },
        }) },
        pendingSettings: { deviceId: mockDevice.device_id,
          optionChanges: [{ sensorId: 'Stereo Module', optionId: 'Laser Power', value: 200 }] },
      })
      const fields: unknown[] = []
      server.use(http.put('/api/v1/devices/:deviceId/sensors/0/options/:field', ({ params }) => {
        fields.push(params.field)
        return new HttpResponse(null)
      }))

      await useAppStore.getState().applyProposedSettings()

      expect(fields).toEqual(['laser_power'])
    })

    it('turns on the stream the chatbot names as the prompt lists it, "Infrared 1", not its namesake', async () => {
      const ir = (index: number) => createMockStreamConfig({ stream_type: 'infrared', stream_name: streamName('infrared', index), enable: false })
      useAppStore.setState({
        deviceStates: { [mockDevice.device_id]: createMockDeviceState(mockDevice, { streamConfigs: [ir(1), ir(2)] }) },
        pendingSettings: { deviceId: mockDevice.device_id, streamConfigs: [{ ...ir(1), enable: true }] },
      })

      await useAppStore.getState().applyProposedSettings()

      expect(useAppStore.getState().deviceStates[mockDevice.device_id].streamConfigs.map(c => c.enable)).toEqual([true, false])
    })

    it('turns on the stream of a proposal without a stream_name by its stream_type', async () => {
      const off = (stream_type: string) => createMockStreamConfig({ stream_type, stream_name: streamName(stream_type), enable: false })
      const depth: Partial<StreamConfig> = createMockStreamConfig({ enable: true })
      delete depth.stream_name // as an AI answer without one
      useAppStore.setState({
        deviceStates: { [mockDevice.device_id]: createMockDeviceState(mockDevice, { streamConfigs: [off('depth'), off('color')] }) },
        pendingSettings: { deviceId: mockDevice.device_id, streamConfigs: [depth as StreamConfig] },
      })

      await useAppStore.getState().applyProposedSettings()

      expect(useAppStore.getState().deviceStates[mockDevice.device_id].streamConfigs.map(c => c.enable)).toEqual([true, false])
    })
  })

  describe('Post-processing defaults', () => {
    // Opens the mock device; the filters the viewer turns on, in the order it does, go to the returned list
    async function open(filters: Record<string, { enabled: boolean; options: OptionMap }>) {
      const enabled: string[] = []
      server.use(
        http.get('/api/v1/devices/:deviceId/sensors/:sensorIndex/filters/', ({ params }) =>
          HttpResponse.json(params.sensorIndex === '0' ? filters : {})),
        http.put('/api/v1/devices/:deviceId/sensors/:sensorIndex/filters/:name/enabled', async ({ params, request }) => {
          if (((await request.json()) as { value: boolean }).value) enabled.push(params.name as string)
          return HttpResponse.json({})
        }),
      )
      await useAppStore.getState().openDevice(mockDevice)
      await vi.waitFor(() => expect(useAppStore.getState().deviceStates[mockDevice.device_id]?.controls).not.toEqual({}))
      return enabled
    }
    const off = { enabled: false, options: {} }

    it('starts a fresh device with the legacy viewer filters', async () => {
      const enabled = await open({ 'Decimation Filter': off, 'Spatial Filter': off, 'Temporal Filter': off,
        'Hole Filling Filter': off, 'Threshold Filter': off })
      // One at a time, last first: wait for all, or a late one lands in the next test
      await vi.waitFor(() => expect(enabled).toEqual(['Temporal Filter', 'Spatial Filter', 'Decimation Filter']))
    })

    it('keeps the filters a client already chose on the server', async () => {
      const enabled = await open({ 'Spatial Filter': { ...off, enabled: true }, 'Temporal Filter': off })
      await new Promise((r) => setTimeout(r, 50)) // a default would be sent at once
      expect(enabled).toEqual([])
    })
  })

  describe('Device States', () => {
    it('stores device state by device_id', () => {
      const device = createMockDevice()
      const deviceState = createMockDeviceState(device)
      
      useAppStore.setState({
        devices: [device],
        deviceStates: { [device.device_id]: deviceState },
      })
      
      const state = useAppStore.getState()
      expect(state.deviceStates[device.device_id]).toEqual(deviceState)
    })

    it('getActiveDevices returns the opened devices: those with a state', () => {
      const device1 = createMockDevice({ device_id: 'device-1' })
      const device2 = createMockDevice({ device_id: 'device-2' })

      useAppStore.setState({
        devices: [device1, device2],
        deviceStates: { [device1.device_id]: createMockDeviceState(device1) },
      })
      
      const activeDevices = useAppStore.getState().getActiveDevices()
      expect(activeDevices).toHaveLength(1)
      expect(activeDevices[0].device.device_id).toBe('device-1')
    })

    it('isAnyDeviceStreaming returns true when a device is streaming', () => {
      const device = createMockDevice()
      const deviceState = createMockDeviceState(device, STREAMING)

      useAppStore.setState({
        devices: [device],
        deviceStates: { [device.device_id]: deviceState },
      })
      
      expect(useAppStore.getState().isAnyDeviceStreaming()).toBe(true)
    })

    it('isAnyDeviceStreaming returns false when no devices are streaming', () => {
      const device = createMockDevice()
      const deviceState = createMockDeviceState(device)

      useAppStore.setState({
        devices: [device],
        deviceStates: { [device.device_id]: deviceState },
      })
      
      expect(useAppStore.getState().isAnyDeviceStreaming()).toBe(false)
    })
  })

  describe('fetchDevices', () => {
    const presentDevice = createMockDevice({ device_id: 'present-1', info: { serial_number: 'present-1' } })
    const goneDevice = createMockDevice({ device_id: 'gone-1', info: { serial_number: 'gone-1' } })

    it('never drops a caller: every fetch reaches the backend', async () => {
      let seen = 0
      server.use(
        http.get('/api/v1/devices/', async () => {
          seen += 1
          await new Promise((resolve) => setTimeout(resolve, 20))
          return HttpResponse.json([presentDevice.info])
        })
      )

      const first = useAppStore.getState().fetchDevices()
      await useAppStore.getState().fetchDevices()
      await first

      expect(seen).toBe(2)
      expect(useAppStore.getState().devices.map((d) => d.device_id)).toEqual(['present-1'])
    })

    it('ignores a response older than one already applied', async () => {
      let call = 0
      server.use(
        http.get('/api/v1/devices/', async () => {
          call += 1
          if (call === 1) {
            // First request is slow and returns a list the second one supersedes.
            await new Promise((resolve) => setTimeout(resolve, 40))
            return HttpResponse.json([goneDevice.info])
          }
          return HttpResponse.json([presentDevice.info])
        })
      )

      const stale = useAppStore.getState().fetchDevices()
      await useAppStore.getState().fetchDevices()
      await stale

      expect(useAppStore.getState().devices.map((d) => d.device_id)).toEqual(['present-1'])
    })
  })

  describe('Stream Configuration', () => {
    it('can set stream configs directly via setState', () => {
      const device = createMockDevice()
      const config = {
        stream_type: 'depth' as const,
        format: 'Z16',
        enabled: true,
        enable: true,
        resolution: { width: 1280, height: 720 },
        framerate: 30,
      }
      const deviceState = createMockDeviceState(device, {
        streamConfigs: [config],
      })
      
      useAppStore.setState({
        devices: [device],
        deviceStates: { [device.device_id]: deviceState },
      })
      
      const state = useAppStore.getState()
      const configs = state.deviceStates[device.device_id].streamConfigs
      expect(configs).toContainEqual(config)
    })
  })

  describe('Stream profiles', () => {
    const depthId = 0

    async function loadSensors() {
      useAppStore.setState({ deviceStates: { [mockDevice.device_id]: createMockDeviceState(mockDevice) } })
      await useAppStore.getState().fetchSensors(mockDevice.device_id)
      return useAppStore.getState().deviceStates[mockDevice.device_id]
    }

    it("applies a chatbot option change to the sensor at its index, whatever name it gives", async () => {
      await loadSensors()
      let written = ''
      server.use(http.put('/api/v1/devices/:deviceId/sensors/:sensorIndex/options/:optionId', ({ params }) => {
        written = `${params.sensorIndex}/${params.optionId}`
        return HttpResponse.json(null)
      }))
      useAppStore.setState({ pendingSettings: { deviceId: mockDevice.device_id,
        optionChanges: [{ sensorIndex: 1, sensorId: 'no such name', optionId: 'exposure', value: 5 }] } })

      await useAppStore.getState().applyProposedSettings()

      expect(written).toBe('1/exposure')
    })

    function captureStart() {
      const bodies: unknown[] = []
      server.use(http.post('/api/v1/devices/:deviceId/sensors/:sensorIndex/open', async ({ request }) => {
        bodies.push(await request.json())
        return HttpResponse.json(null)
      }))
      return bodies
    }

    const rowOf = (stream: string, format: string, width: number, fps: number) =>
      mockDepthSensorProfiles.find(p => p.stream_type === stream && p.format === format && p.width === width && p.fps === fps)!

    it('starts every stream on the SDK default, and infrared at the default depth resolution/fps', async () => {
      const state = await loadSensors()
      const pick = (s: string) => state.streamConfigs.find(c => c.stream_name === s)!
      expect(pick('Depth')).toMatchObject({ resolution: { width: 848, height: 480 }, framerate: 30 })
expect(pick('Infrared 1')).toMatchObject({ format: 'y8', resolution: { width: 848, height: 480 }, framerate: 30 })
      expect(pick('Color')).toMatchObject({ format: 'rgb8', resolution: { width: 1280, height: 720 }, framerate: 30 })
      expect([pick('Accel').framerate, pick('Gyro').framerate]).toEqual([100, 200])
    })

    it('hides infrared index 0', async () => {
      const ir0 = { ...rowOf('infrared', 'y8', 848, 30), stream_index: 0, stream_name: 'Infrared' }
      server.use(http.get('/api/v1/devices/:deviceId/sensors/', () =>
        HttpResponse.json([{ ...mockSensors[0], stream_profiles: [...mockDepthSensorProfiles, ir0] }])))

      const state = await loadSensors()

      expect(state.streamConfigs.map(c => c.stream_name)).not.toContain('Infrared')
      expect(state.sensors[0].stream_profiles).not.toContainEqual(ir0)
    })

    it('starts the sensor with the listed profile of each enabled stream', async () => {
      const state = await loadSensors()
      const ir = state.streamConfigs.find(c => c.stream_name === 'Infrared 1')!
      useAppStore.getState().updateStreamConfig(mockDevice.device_id, { ...ir, enable: true })
      const bodies = captureStart()

      await useAppStore.getState().startSensorStreaming(mockDevice.device_id, depthId)

      expect(bodies).toEqual([[rowOf('depth', 'z16', 848, 30), rowOf('infrared', 'y8', 848, 30)]])
      expect(useAppStore.getState().deviceStates[mockDevice.device_id].sensorStreamingStatus[depthId])
        .toMatchObject({ is_streaming: true, profiles: [rowOf('depth', 'z16', 848, 30), rowOf('infrared', 'y8', 848, 30)] })
    })

    it('does not start a format the selected resolution lacks', async () => {
      const state = await loadSensors()
      const ir = state.streamConfigs.find(c => c.stream_name === 'Infrared 1')!
      useAppStore.getState().updateStreamConfig(mockDevice.device_id, { ...ir, format: 'y16', enable: true })
      const bodies = captureStart()

      await useAppStore.getState().startSensorStreaming(mockDevice.device_id, depthId)

      expect(bodies).toEqual([])
      expect(useAppStore.getState().error).toBe('Infrared 1 has no y16 profile at 848x480 30fps')
    })

    // A sensor some client already streams, as the server lists it
    function serveActive(active: SupportedStreamProfile[]) {
      server.use(http.get('/api/v1/devices/:deviceId/sensors/', () =>
        HttpResponse.json([mockSensors[0], ...mockSensors.slice(1)].map((s, i) =>
          ({ ...s, ...(i === 0 ? { active_streams: active } : {}) })))))
    }

    it('picks up the streams another client started', async () => {
      const running = [rowOf('depth', 'z16', 1280, 15), rowOf('infrared', 'y8', 1280, 15)]
      serveActive(running)

      const state = await loadSensors()

      expect(state.sensorStreamingStatus[depthId]).toMatchObject({ is_streaming: true, profiles: running })
expect(state.streamConfigs.filter(c => c.sensor_index === depthId).map(c => [c.stream_name, c.enable]))
        .toEqual([['Depth', true], ['Infrared 1', true]])
      expect(state.streamConfigs.filter(c => c.sensor_index === depthId).map(c => [c.resolution.width, c.framerate]))
        .toEqual([[1280, 15], [1280, 15]])
      expect(isStreaming(state)).toBe(true)
    })

    it('follows a stop another client made, as the server pushes it', async () => {
      serveActive([rowOf('depth', 'z16', 848, 30)])
      await loadSensors()

      useAppStore.getState().applyStreaming(mockDevice.device_id, { [depthId]: [] })

      const state = useAppStore.getState().deviceStates[mockDevice.device_id]
      expect(state.sensorStreamingStatus[depthId]).toMatchObject({ is_streaming: false, profiles: [] })
      expect(isStreaming(state)).toBe(false)
    })

    it('shows a sensor whose close failed as the server still has it', async () => {
      serveActive([rowOf('depth', 'z16', 848, 30)])
      await loadSensors()
      server.use(http.post('/api/v1/devices/:deviceId/sensors/:sensorIndex/:step', () =>
        HttpResponse.json({ detail: 'refused' }, { status: 400 })))

      await useAppStore.getState().stopSensorStreaming(mockDevice.device_id, depthId)

      expect(useAppStore.getState().deviceStates[mockDevice.device_id].sensorStreamingStatus[depthId])
        .toMatchObject({ is_streaming: true, pendingOp: null })
      expect(useAppStore.getState().error).toMatch(/Failed to stop sensor/)
    })

    it('shows a sensor whose stop failed as stopped: the device is gone', async () => {
      serveActive([rowOf('depth', 'z16', 848, 30)])
      await loadSensors()
      server.use(
        http.post('/api/v1/devices/:deviceId/sensors/:sensorIndex/:step', () =>
          HttpResponse.json({ detail: 'Not found' }, { status: 404 })),
        http.get('/api/v1/devices/:deviceId/sensors/', () =>
          HttpResponse.json({ detail: 'Not found' }, { status: 404 })))

      await useAppStore.getState().stopSensorStreaming(mockDevice.device_id, depthId)

      expect(useAppStore.getState().deviceStates[mockDevice.device_id].sensorStreamingStatus[depthId])
        .toMatchObject({ is_streaming: false, pendingOp: null })
      expect(useAppStore.getState().error).toMatch(/Failed to stop sensor/)
    })

    it('keeps the profile objects while they stay the same, so tiles keep their sockets', async () => {
      const running = [rowOf('depth', 'z16', 848, 30)]
      serveActive(running)
      const before = (await loadSensors()).sensorStreamingStatus[depthId].profiles

      useAppStore.getState().applyStreaming(mockDevice.device_id, { [depthId]: running.map(p => ({ ...p })) })

      expect(useAppStore.getState().deviceStates[mockDevice.device_id].sensorStreamingStatus[depthId].profiles).toBe(before)
    })

    it('a pushed status keeps a stop in flight and which streams this page started', async () => {
      serveActive([rowOf('depth', 'z16', 848, 30)])
      await loadSensors()
      useAppStore.setState((s) => {
        const ds = s.deviceStates[mockDevice.device_id]
        return { deviceStates: { [mockDevice.device_id]: { ...ds, sensorStreamingStatus: {
          [depthId]: { ...ds.sensorStreamingStatus[depthId], pendingOp: 'stopping', startedHere: true } } } } }
      })

      useAppStore.getState().applyStreaming(mockDevice.device_id, { [depthId]: [rowOf('depth', 'z16', 848, 30)] })

      expect(useAppStore.getState().deviceStates[mockDevice.device_id].sensorStreamingStatus[depthId])
        .toMatchObject({ pendingOp: 'stopping', startedHere: true, is_streaming: false })
    })

    it('a start whose push came first keeps the pushed profile objects', async () => {
      await loadSensors()
      captureStart()
      const pushed = { ...rowOf('depth', 'z16', 848, 30) }
      useAppStore.getState().applyStreaming(mockDevice.device_id, { [depthId]: [pushed] })

      await useAppStore.getState().startSensorStreaming(mockDevice.device_id, depthId)

      expect(useAppStore.getState().deviceStates[mockDevice.device_id].sensorStreamingStatus[depthId])
        .toMatchObject({ is_streaming: true, startedHere: true })
      expect(useAppStore.getState().deviceStates[mockDevice.device_id].sensorStreamingStatus[depthId].profiles![0]).toBe(pushed)
    })
  })

  describe('Aggregate Getters', () => {
it('isAnyDeviceStreaming tracks deviceStates after a state update', () => {
      const device = createMockDevice()

      expect(useAppStore.getState().isAnyDeviceStreaming()).toBe(false)

      useAppStore.setState({
        devices: [device],
        deviceStates: {
          [device.device_id]: createMockDeviceState(device, STREAMING),
        },
      })

      expect(useAppStore.getState().isAnyDeviceStreaming()).toBe(true)
    })
  })
})

describe('refreshControlGroup', () => {
  it('reads the group another client wrote and shows what the device now holds', async () => {
    const device = createMockDevice()
    const option = createMockOption({ option_id: 'exposure', current_value: 100 })
    const ds = createMockDeviceState(device, {
      controls: { 'sensors/0/options': { section: 'Controls', sensorIndex: 0, name: '', options: [option] } },
    })
    useAppStore.setState({ deviceStates: { [device.device_id]: ds } })
    const { option_id, ...wire } = option
    server.use(http.get('/api/v1/devices/:deviceId/sensors/0/options/', () =>
      HttpResponse.json({ [option_id]: { ...wire, current_value: 200 } })))

    await useAppStore.getState().refreshControlGroup(device.device_id, 'sensors/0/options')

    expect(useAppStore.getState().deviceStates[device.device_id].controls['sensors/0/options'].options[0].current_value)
      .toBe(200)
  })
  it('hides an option the device cannot read now, as a temperature while not streaming', async () => {
    const device = createMockDevice()
    const option = createMockOption({ option_id: 'asic_temperature', current_value: 30 })
    useAppStore.setState({ deviceStates: { [device.device_id]: createMockDeviceState(device, {
      controls: { 'sensors/0/options': { section: 'Controls', sensorIndex: 0, name: '', options: [option] } } }) } })
    const { option_id, ...wire } = option
    server.use(http.get('/api/v1/devices/:deviceId/sensors/0/options/', () =>
      HttpResponse.json({ [option_id]: { ...wire, current_value: null } })))

    await useAppStore.getState().applyOptionsChanged(device.device_id, 'sensors/0/options', { asic_temperature: null })

    expect(useAppStore.getState().deviceStates[device.device_id].controls['sensors/0/options'].options).toEqual([])
  })
  it('shows the values the SDK reported without reading the group again', async () => {
    const device = createMockDevice()
    const options = [createMockOption({ option_id: 'exposure', current_value: 100 }),
      createMockOption({ option_id: 'enable_auto_exposure', current_value: 1 })]
    useAppStore.setState({ deviceStates: { [device.device_id]: createMockDeviceState(device, {
      controls: { 'sensors/0/options': { section: 'Controls', sensorIndex: 0, name: '', options } } }) } })
    let reads = 0
    server.use(http.get('/api/v1/devices/:deviceId/sensors/0/options/', () => { reads++; return HttpResponse.json({}) }))

    await useAppStore.getState().applyOptionsChanged(device.device_id, 'sensors/0/options',
      { exposure: 5000, enable_auto_exposure: 0 })

    expect(useAppStore.getState().deviceStates[device.device_id].controls['sensors/0/options'].options
      .map(o => o.current_value)).toEqual([5000, 0])
    expect(reads).toBe(0)
  })
  it('shows what the device took after its own write, which may be clamped', async () => {
    const device = createMockDevice()
    useAppStore.setState({ deviceStates: { [device.device_id]: createMockDeviceState(device, {
      controls: { colorizer: { section: 'Controls', sensorIndex: 0, name: '',
        options: [createMockOption({ option_id: 'max_distance', current_value: 6 })] } } }) } })
    server.use(
      http.put('/api/v1/devices/:deviceId/colorizer/max_distance', () => HttpResponse.json(null)),
      http.get('/api/v1/devices/:deviceId/colorizer/max_distance', () => HttpResponse.json({ current_value: 16 })))

    await useAppStore.getState().setControl(device.device_id, 'colorizer', 'max_distance', 99)

    expect(useAppStore.getState().deviceStates[device.device_id].controls.colorizer.options[0].current_value).toBe(16)
  })

  it('keeps a write that went through when reading it back fails, and reads the group again', async () => {
    const device = createMockDevice()
    useAppStore.setState({ error: null, deviceStates: { [device.device_id]: createMockDeviceState(device, {
      controls: { colorizer: { section: 'Controls', sensorIndex: 0, name: '',
        options: [createMockOption({ option_id: 'max_distance', current_value: 6 })] } } }) } })
    server.use(
      http.put('/api/v1/devices/:deviceId/colorizer/max_distance', () => HttpResponse.json(null)),
      http.get('/api/v1/devices/:deviceId/colorizer/max_distance', () => new HttpResponse(null, { status: 404 })),
      http.get('/api/v1/devices/:deviceId/colorizer/', () =>
        HttpResponse.json({ max_distance: createMockOption({ option_id: 'max_distance', current_value: 9 }) })))

    await useAppStore.getState().setControl(device.device_id, 'colorizer', 'max_distance', 9)

    expect(useAppStore.getState().error).toBeNull()
    expect(useAppStore.getState().deviceStates[device.device_id].controls.colorizer.options[0].current_value).toBe(9)
  })
})
