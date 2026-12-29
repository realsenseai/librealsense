import { describe, it, expect, vi, beforeEach } from 'vitest'
import { act, fireEvent, screen, waitFor, within } from '@testing-library/react'
import userEvent from '@testing-library/user-event'
import { render, createMockDevice, createMockDeviceState, createMockSensor, createMockOption } from '../../utils/test-utils'
import { DevicePanel } from '@/components/DevicePanel'
import { useAppStore } from '@/store'
import { apiClient } from '@/api/client'
import { VERSIONS_DB_URL } from '@/api/firmware'
import { http, HttpResponse } from 'msw'
import { server } from '../../mocks/server'
import type { DeviceState } from '@/api/types'
import { COLOR, DEPTH, OG, perceptionDevice } from '../../mocks/fixtures/perception'

describe('DevicePanel', () => {
  beforeEach(() => {
    // Reset store state before each test
    // Mock fetchDevices to prevent side effects
    useAppStore.setState({
      devices: [],
      deviceStates: {},
      isLoadingDevices: false,
      error: null,
      fetchDevices: vi.fn().mockResolvedValue(undefined),
      clearError: vi.fn(),
      resetDevice: vi.fn().mockResolvedValue(undefined),
      isAnyDeviceStreaming: () => false,
      updateStreamConfig: vi.fn(),
      updateSensorConfig: vi.fn(),
      setOption: vi.fn().mockResolvedValue(undefined),
      startSensorStreaming: vi.fn().mockResolvedValue(undefined),
      stopSensorStreaming: vi.fn().mockResolvedValue(undefined),
      checkFirmwareUpdates: vi.fn().mockResolvedValue(undefined),
    })
  })

  describe('Empty State', () => {
    it('shows "No devices found" when no devices are connected and not loading', async () => {
      // Set up a fetchDevices that doesn't change state
      const fetchDevices = vi.fn().mockImplementation(() => Promise.resolve())
      useAppStore.setState({ 
        isLoadingDevices: false, 
        devices: [],
        fetchDevices,
      })
      render(<DevicePanel />)
      
      // Wait for initial render to settle
      await waitFor(() => {
        expect(screen.getByText('No devices found')).toBeInTheDocument()
      })
      expect(screen.getByText('Connect a RealSense device')).toBeInTheDocument()
    })

    it('shows loading message when loading with no devices', () => {
      render(<DevicePanel />, {
        initialStoreState: { isLoadingDevices: true, devices: [] },
      })

      expect(screen.getByText('Searching for devices...')).toBeInTheDocument()
    })
  })

  describe('Device List', () => {
    it('renders device cards when devices are connected', () => {
      const mockDevice = createMockDevice()
      
      render(<DevicePanel />, {
        initialStoreState: {
          devices: [mockDevice],
          deviceStates: {},
        },
      })
      
      expect(screen.getByText('RealSense D435')).toBeInTheDocument()
    })

    it('shows multiple devices when connected', () => {
      const device1 = createMockDevice({ device_id: 'device-1', info: { name: 'D435', serial_number: '111' } })
      const device2 = createMockDevice({ device_id: 'device-2', info: { name: 'D455', serial_number: '222' } })
      
      render(<DevicePanel />, {
        initialStoreState: {
          devices: [device1, device2],
          deviceStates: {},
        },
      })
      
      expect(screen.getByText('D435')).toBeInTheDocument()
      expect(screen.getByText('D455')).toBeInTheDocument()
    })

    it('displays device serial number', () => {
      const mockDevice = createMockDevice({ info: { serial_number: 'TEST-SERIAL-123' } })

      render(<DevicePanel />, {
        initialStoreState: { devices: [mockDevice], deviceStates: {} },
      })

      expect(screen.getByText(/TEST-SERIAL-123/)).toBeInTheDocument()
    })

    it('displays firmware version', () => {
      const mockDevice = createMockDevice({ info: { firmware_version: '5.16.0.1' } })
      
      render(<DevicePanel />, {
        initialStoreState: {
          devices: [mockDevice],
          deviceStates: {},
        },
      })
      
      expect(screen.getByText(/5\.16\.0\.1/)).toBeInTheDocument()
    })

    it('shows a camera in recovery mode, which has no serial number, as legacy does', () => {
      const dfu = createMockDevice({ device_id: 'UPD-1', info: { name: 'Intel RealSense D4XX Recovery' } })
      delete dfu.info.serial_number

      render(<DevicePanel />, { initialStoreState: { devices: [dfu], deviceStates: {} } })

      expect(screen.getByText('Intel RealSense D4XX Recovery')).toBeInTheDocument()
      expect(screen.getByText('S/N: Unknown')).toBeInTheDocument()
    })
  })

  describe('Error Handling', () => {
    it('displays error message when error is set', () => {
      render(<DevicePanel />, {
        initialStoreState: {
          devices: [],
          error: 'Failed to connect to device',
        },
      })
      
      expect(screen.getByText('Failed to connect to device')).toBeInTheDocument()
    })

    it('allows dismissing error messages', async () => {
      const clearError = vi.fn()
      useAppStore.setState({ clearError })
      
      render(<DevicePanel />, {
        initialStoreState: {
          devices: [],
          error: 'Some error occurred',
        },
      })
      
      const dismissButton = screen.getByText('×')
      await userEvent.click(dismissButton)
      
      expect(clearError).toHaveBeenCalled()
    })
  })

  describe('Header', () => {
    it('renders "Devices" header', () => {
      render(<DevicePanel />)

      expect(screen.getByText('Devices')).toBeInTheDocument()
    })
  })

  describe('Firmware Update Proposal', () => {
    const outdated = (overrides = {}) => {
      const device = createMockDevice({
        info: { serial_number: '123456789012', firmware_version: '5.17.0.10' },
        ...overrides,
      })
      const ds = createMockDeviceState(device, { firmware: { recommended: '5.17.3.10' } })
      return { device, ds }
    }

    it('toasts an update proposal naming the device and serial when firmware is outdated', async () => {
      const { device, ds } = outdated()
      render(<DevicePanel />, {
        initialStoreState: { devices: [device], deviceStates: { [device.device_id]: ds } },
      })

      const toast = await screen.findByText(/firmware 5\.17\.0\.10 → 5\.17\.3\.10 is available/)
      expect(toast).toHaveTextContent(`S/N ${device.info.serial_number}`)
      expect(toast).toHaveTextContent(device.info.name)
      expect(screen.getByRole('button', { name: 'Update' })).toBeInTheDocument()
    })

    it('the toast Update action updates that device with the recommended image', async () => {
      const { device, ds } = outdated()
      server.use(
        http.get(VERSIONS_DB_URL, () => HttpResponse.json({ versions: [{ device_name: device.info.name,
          policy_type: 'RECOMMENDED', component: 'FIRMWARE', version: '5.17.3.10', platform: '*',
          link: 'https://example.test/fw.bin' }] })),
        http.get('https://example.test/fw.bin', () => HttpResponse.arrayBuffer(new ArrayBuffer(2))),
      )
      const updateFirmware = vi.spyOn(apiClient, 'updateFirmware').mockResolvedValue()
      render(<DevicePanel />, {
        initialStoreState: { devices: [device], deviceStates: { [device.device_id]: ds } },
      })

      await userEvent.click(await screen.findByRole('button', { name: 'Update' }))
      await waitFor(() => expect(updateFirmware).toHaveBeenCalledWith(device.device_id, expect.any(Blob), expect.any(Function)))
      expect(await screen.findByText('✓ Update Complete')).toBeInTheDocument()
    })

    it('does not toast when firmware is up to date', async () => {
      const device = createMockDevice({ info: { firmware_version: '5.17.3.10' } })
      const ds = createMockDeviceState(device, { firmware: { recommended: '5.17.3.10' } })
      render(<DevicePanel />, {
        initialStoreState: { devices: [device], deviceStates: { [device.device_id]: ds } },
      })

      await waitFor(() => expect(screen.getByText('Devices')).toBeInTheDocument())
      expect(screen.queryByText(/is available/)).not.toBeInTheDocument()
    })

    it('toasts only once per recommended version', async () => {
      const { device, ds } = outdated()
      render(<DevicePanel />, {
        initialStoreState: { devices: [device], deviceStates: { [device.device_id]: ds } },
      })
      await screen.findByText(/is available/)

      // A re-enumeration that reports the same recommendation must not re-prompt.
      useAppStore.setState({
        deviceStates: { [device.device_id]: { ...ds, firmware: { ...ds.firmware! } } },
      })

      await waitFor(() => expect(screen.getAllByText(/is available/)).toHaveLength(1))
    })

    it('keeps firmware state off the card entirely — the toast owns it', () => {
      const device = createMockDevice()
      const ds = createMockDeviceState(device, {
        firmware: { current: '5.17.3.10', recommended: '5.17.3.10', status: 'up_to_date' },
      })
      render(<DevicePanel />, {
        initialStoreState: { devices: [device], deviceStates: { [device.device_id]: ds } },
      })

      expect(screen.queryByText(/up to date/i)).not.toBeInTheDocument()
      expect(screen.queryByText(/Download firmware/)).not.toBeInTheDocument()
    })
  })

  describe('Outdated SDK', () => {
    const connect = (sdk_version: string) => {
      const devices = ['D555', 'D585'].map((id) => createMockDevice({ device_id: id, info: { name: `RealSense ${id}` } }))
      const versionsList = vi.fn(() => HttpResponse.json({ versions: [{ device_name: 'Intel RealSense D5*',
        policy_type: 'RECOMMENDED', component: 'LIBREALSENSE', version: '2.59.2', platform: '*',
        link: 'https://example.test/release' }] }))
      server.use(http.get(VERSIONS_DB_URL, versionsList))
      const show = () => render(<DevicePanel />, { initialStoreState: { devices, health: { sdk_version, warnings: [] } } })
      const relist = () => act(async () => {
        useAppStore.setState({ devices: [...devices] })
        await new Promise((r) => setTimeout(r, 50))
      })
      return { versionsList, show, relist }
    }

    it('looks up each camera and toasts once, with a link to the recommended SDK', async () => {
      const { versionsList, show, relist } = connect('2.58.4.10922')
      show()
      await screen.findByText(/SDK 2\.58\.4\.10922 is outdated: 2\.59\.2 is recommended/)
      expect(screen.getByRole('link', { name: 'Get it' })).toHaveAttribute('href', 'https://example.test/release')

      await relist()
      expect(versionsList).toHaveBeenCalledTimes(2)
      expect(screen.getAllByText(/is outdated/)).toHaveLength(1)
    })

    it('tries again on the next device list after a failed lookup', async () => {
      const { versionsList, show, relist } = connect('2.58.4.10922')
      versionsList.mockImplementationOnce(() => HttpResponse.error() as never).mockImplementationOnce(() => HttpResponse.error() as never)
      show()
      await waitFor(() => expect(versionsList).toHaveBeenCalledTimes(2))
      expect(screen.queryByText(/is outdated/)).not.toBeInTheDocument()

      await relist()
      expect(screen.getByText(/is outdated/)).toBeInTheDocument()
    })

    it('does not toast on the recommended SDK, whose build number the list omits', async () => {
      const { versionsList, show, relist } = connect('2.59.2.11152')
      show()
      await waitFor(() => expect(versionsList).toHaveBeenCalledTimes(2))
      await relist()
      expect(screen.queryByText(/is outdated/)).not.toBeInTheDocument()
    })
  })

  describe('Advanced Mode', () => {
    // advanced_mode as the camera info reports it: YES, NO, or no key on a device without it
    const withAdvancedMode = (advanced_mode?: string, overrides: Partial<ReturnType<typeof createMockDeviceState>> = {}) => {
      const device = createMockDevice({ info: advanced_mode ? { advanced_mode } : {} })
      const ds = createMockDeviceState(device, overrides)
      return { device, ds }
    }

    const openMenu = async () =>
      userEvent.click(await screen.findByTitle('Device actions'))

    it('hides the toggle on devices that do not support advanced mode', async () => {
      const { device, ds } = withAdvancedMode()
      render(<DevicePanel />, {
        initialStoreState: { devices: [device], deviceStates: { [device.device_id]: ds } },
      })

      await openMenu()
      expect(screen.queryByRole('button', { name: /Advanced Mode/ })).not.toBeInTheDocument()
    })

    it('toggles without a confirmation prompt', async () => {
      const toggleAdvancedMode = vi.fn().mockResolvedValue(undefined)
      const confirmSpy = vi.spyOn(window, 'confirm').mockReturnValue(false)
      useAppStore.setState({ toggleAdvancedMode })
      const { device, ds } = withAdvancedMode('NO')
      render(<DevicePanel />, {
        initialStoreState: { devices: [device], deviceStates: { [device.device_id]: ds } },
      })

      await openMenu()
      await userEvent.click(screen.getByRole('button', { name: 'Enable Advanced Mode' }))

      expect(confirmSpy).not.toHaveBeenCalled()
      expect(toggleAdvancedMode).toHaveBeenCalledWith(device.device_id, true)
      confirmSpy.mockRestore()
    })

    it('disables the toggle while streaming, as the C++ viewer does', async () => {
      const toggleAdvancedMode = vi.fn().mockResolvedValue(undefined)
      useAppStore.setState({ toggleAdvancedMode })
      const { device, ds } = withAdvancedMode('NO', {
        sensorStreamingStatus: { 0: { sensor_index: 0, is_streaming: true } } })
      render(<DevicePanel />, {
        initialStoreState: { devices: [device], deviceStates: { [device.device_id]: ds } },
      })

      await openMenu()
      const item = screen.getByRole('button', { name: 'Enable Advanced Mode' })
      expect(item).toBeDisabled()

      await userEvent.click(item)
      expect(toggleAdvancedMode).not.toHaveBeenCalled()
    })

    it('offers to disable once advanced mode is on', async () => {
      const toggleAdvancedMode = vi.fn().mockResolvedValue(undefined)
      useAppStore.setState({ toggleAdvancedMode })
      const { device, ds } = withAdvancedMode('YES')
      render(<DevicePanel />, {
        initialStoreState: { devices: [device], deviceStates: { [device.device_id]: ds } },
      })

      await openMenu()
      await userEvent.click(screen.getByRole('button', { name: 'Disable Advanced Mode' }))
      expect(toggleAdvancedMode).toHaveBeenCalledWith(device.device_id, false)
    })
  })

  describe('Resolution and FPS', () => {
    const row = (width: number, height: number, fps: number) =>
      ({ stream_type: 'depth', stream_index: 0, format: 'z16', width, height, fps, default: false, unique_id: 0, stream_name: 'Depth' })

    async function renderSensor(framerate: number, updateStreamConfig = vi.fn()) {
      const device = createMockDevice()
      const sensor = createMockSensor({
        sensor_index: 0,
        stream_profiles: [row(848, 480, 90), row(848, 480, 30), row(1280, 720, 15), row(1280, 720, 30)],
      })
      const deviceState = createMockDeviceState(device, {
        sensors: [sensor],
streamConfigs: [{ sensor_index: 0, stream_type: 'depth', stream_name: 'Depth', format: 'z16',
          resolution: { width: 848, height: 480 }, framerate, enable: true }],
      })
      render(<DevicePanel />, {
        initialStoreState: { devices: [device], deviceStates: { [device.device_id]: deviceState }, updateStreamConfig },
      })
      await userEvent.click(screen.getByText('Stereo Module'))
      return updateStreamConfig
    }

    it('offers every fps the sensor has, like the C++ viewer', async () => {
      await renderSensor(30)
      const fps = screen.getByTestId('sensor-fps') as HTMLSelectElement
      expect([...fps.options].map(o => o.value)).toEqual(['15', '30', '90'])
    })

    it('keeps the picked resolution and moves fps onto one it has', async () => {
      const updateStreamConfig = await renderSensor(90)
      await userEvent.selectOptions(screen.getByTestId('sensor-resolution'), '1280x720')
      expect(updateStreamConfig).toHaveBeenLastCalledWith(expect.anything(),
        expect.objectContaining({ resolution: { width: 1280, height: 720 }, framerate: 15 }))
    })
  })

  describe('Control Search', () => {
    // The search covers one sensor's controls and lives inside its panel, so the sensor
    // has to be expanded before there is a box to type in.
    async function renderWithControls(overrides: {
      options?: ReturnType<typeof createMockOption>[]
      setControl?: ReturnType<typeof vi.fn>
    } = {}) {
      const device = createMockDevice()
      const sensor = createMockSensor({ sensor_index: 0, name: 'Stereo Module' })
      const options = overrides.options ?? [
        createMockOption({ option_id: 'Exposure', name: 'Exposure' }),
        createMockOption({ option_id: 'Gain', name: 'Gain' }),
        createMockOption({ option_id: 'Laser_Power', name: 'Laser Power' }),
      ]
      const deviceState = createMockDeviceState(device, {
        sensors: [sensor],
        controls: {
          'sensors/0/options': {
            section: 'Controls', sensorIndex: 0, name: '', options,
          },
        },
      })
      render(<DevicePanel />, {
        initialStoreState: {
          devices: [device],
          deviceStates: { [device.device_id]: deviceState },
          ...(overrides.setControl ? { setControl: overrides.setControl } : {}),
        },
      })
      await userEvent.click(screen.getByText('Stereo Module'))
    }

    it('renders the control search box for an active device', async () => {
      await renderWithControls()
      expect(screen.getByPlaceholderText('Search controls…')).toBeInTheDocument()
    })

    it('filters to matching controls and auto-expands, hiding non-matches', async () => {
      await renderWithControls()
      await userEvent.type(screen.getByPlaceholderText('Search controls…'), 'gain')

      await waitFor(() => expect(screen.getByText('Gain')).toBeInTheDocument())
      expect(screen.queryByText('Exposure')).not.toBeInTheDocument()
      expect(screen.queryByText('Laser Power')).not.toBeInTheDocument()
    })

    it('matches a control name mid-word, case-insensitively', async () => {
      await renderWithControls()
      await userEvent.type(screen.getByPlaceholderText('Search controls…'), 'POWER')

      await waitFor(() => expect(screen.getByText('Laser Power')).toBeInTheDocument())
      expect(screen.queryByText('Gain')).not.toBeInTheDocument()
    })

    it('shows no results for a term that appears in no control label', async () => {
      await renderWithControls()
      await userEvent.type(screen.getByPlaceholderText('Search controls…'), 'option')

      await waitFor(() => expect(screen.getByText(/No controls match/)).toBeInTheDocument())
      expect(screen.queryByText('Exposure')).not.toBeInTheDocument()
      expect(screen.queryByText('Gain')).not.toBeInTheDocument()
    })

    it('restores every option of a category, including ones the search hides', async () => {
      const setControl = vi.fn().mockResolvedValue(undefined)
      await renderWithControls({
        setControl,
        options: [
          createMockOption({
            option_id: 'Exposure', name: 'Exposure',
            current_value: 100, default_value: 50,
          }),
          createMockOption({
            option_id: 'Gain', name: 'Gain',
            current_value: 32, default_value: 16,
          }),
        ],
      })
      await userEvent.type(screen.getByPlaceholderText('Search controls…'), 'gain')
      await waitFor(() => expect(screen.getByText('Gain')).toBeInTheDocument())

      await userEvent.click(screen.getByTitle('Restore Controls to defaults'))

      await waitFor(() => expect(setControl).toHaveBeenCalledTimes(2))
      expect(setControl).toHaveBeenCalledWith('test-device-1', 'sensors/0/options', 'Exposure', 50)
      expect(setControl).toHaveBeenCalledWith('test-device-1', 'sensors/0/options', 'Gain', 16)
    })

    it('shows a no-match message and collapses the section again on X', async () => {
      await renderWithControls()
      const input = screen.getByPlaceholderText('Search controls…')
      await userEvent.type(input, 'zzzqqq')

      await waitFor(() => expect(screen.getByText(/No controls match/)).toBeInTheDocument())

      await userEvent.click(screen.getByTitle('Clear search'))
      expect(screen.queryByText(/No controls match/)).not.toBeInTheDocument()
      // The search force-opened the Controls section; clearing it returns the section to
      // the state the user left it in, which is closed.
      expect(screen.queryByText('Exposure')).not.toBeInTheDocument()
    })

    // Firmware reports no range for some advanced-mode groups, so a flag in one arrives
    // as min == max == its value rather than as 0..1. It is still a flag.
    it('draws a whole-numbered control that cannot leave 0..1 as a checkbox', async () => {
      await renderWithControls({
        options: [createMockOption({
          option_id: 'ignoreSAD', current_value: 0, default_value: 0,
          min_value: 0, max_value: 0, step: 1,
        })],
      })
      await userEvent.type(screen.getByPlaceholderText('Search controls…'), 'ignore')

      await waitFor(() => expect(screen.getByText('Ignore SAD')).toBeInTheDocument())
      expect(screen.getByRole('checkbox')).toBeInTheDocument()
    })

    // options_changed brings the SDK's polled values about a second late, auto exposure's every second
    it('keeps a slider where the user drags it while new values come in, and writes that value', async () => {
      const setControl = vi.fn().mockResolvedValue(undefined)
      await renderWithControls({
        setControl,
        options: [createMockOption({ option_id: 'Exposure', name: 'Exposure', current_value: 100,
          min_value: 1, max_value: 1000, step: 1 })],
      })
      await userEvent.type(screen.getByPlaceholderText('Search controls…'), 'Exposure')
      const slider = await screen.findByRole('slider')

      fireEvent.mouseDown(slider)
      fireEvent.change(slider, { target: { value: '500' } })
      const id = Object.keys(useAppStore.getState().deviceStates)[0]
      useAppStore.setState((s) => {
        const ds = s.deviceStates[id]
        const group = ds.controls['sensors/0/options']
        return { deviceStates: { [id]: { ...ds, controls: { 'sensors/0/options':
          { ...group, options: [{ ...group.options[0], current_value: 300 }] } } } } }
      })
      await waitFor(() => expect((slider as HTMLInputElement).value).toBe('500'))
      fireEvent.mouseUp(slider)

      expect(setControl).toHaveBeenCalledWith(id, 'sensors/0/options', 'Exposure', 500)
    })
  })
})

describe('Perception panel', () => {
  const show = async (ds: DeviceState) => {
    const setPerceptionStream = vi.fn()
    render(<DevicePanel />, { initialStoreState: {
      devices: [ds.device], deviceStates: { [ds.device.device_id]: ds }, setPerceptionStream, fetchDevices: vi.fn() } })
    await userEvent.click(screen.getByText('Perception'))
    return setPerceptionStream
  }
  const section = (stream: string) => within(screen.getByTestId(`perception-${stream}`))

  it("lists each stream with its BETA badge, profile and own options", async () => {
    await show(perceptionDevice())
    await userEvent.click(screen.getByText('Occupancy Grid'))
    const grid = section('occupancy')
    expect(grid.getByText('BETA')).toBeInTheDocument()
    expect(grid.getByLabelText('Resolution')).toHaveValue('320 x 256')
    expect(grid.getByText('Segmentation')).toBeInTheDocument()
    await userEvent.click(screen.getByText('Object Detection'))
    expect(section('object_detection').getByText('Distance')).toBeInTheDocument()
    expect(section('object_detection').queryByLabelText('Resolution')).not.toBeInTheDocument()
    await userEvent.click(screen.getByText('Sensor Controls'))
    expect(screen.getByText('Global Time Enabled')).toBeInTheDocument()
    expect(screen.queryByText('Occupancy Grid Segmentation')).not.toBeInTheDocument()
  })

  it('turns a stream on while the sensor runs, unless something blocks it', async () => {
    const setPerceptionStream = await show(perceptionDevice({ 2: [OG] }))
    expect(screen.getByTestId('toggle-stream-object_detection')).toBeDisabled() // no Color
    await userEvent.click(screen.getByTestId('toggle-stream-labeled_point_cloud'))
    expect(setPerceptionStream).toHaveBeenCalledWith('test-device-1', expect.objectContaining({ stream_type: 'labeled_point_cloud' }), true)
  })

  it('locks the streams of a running sensor over DDS, where none can join', async () => {
    await show(perceptionDevice({ 1: [COLOR], 2: [OG] }, { connection_type: 'DDS' }))
    expect(screen.getByTestId('toggle-stream-object_detection')).toBeDisabled()
    expect(screen.getByTestId('toggle-stream-occupancy')).toBeDisabled()
  })

  it('marks a module the camera runs for a Perception stream', async () => {
    await show({ ...perceptionDevice({ 2: [OG] }), cameraStreams: { 0: [DEPTH], 2: [OG] } })
    expect(screen.getAllByTestId('running-dot').map(d => d.title)).toEqual(['Active: Depth', 'Active: Occupancy Grid', 'Active'])
  })
})
