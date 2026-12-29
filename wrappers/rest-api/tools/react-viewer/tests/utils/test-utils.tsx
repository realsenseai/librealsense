import { ReactElement, ReactNode } from 'react'
import { render, RenderOptions } from '@testing-library/react'
import { useAppStore } from '@/store'
import type { DeviceInfo, SensorInfo, OptionInfo, StreamConfig, DeviceState, SupportedStreamProfile } from '@/api/types'
import { optionLabel } from '@/api/types'

/**
 * Reset the store to initial state before each test
 */
export function resetStore() {
  useAppStore.setState({
    connection: 'starting',
    health: undefined,
    devices: [],
    deviceStates: {},
    isLoadingDevices: false,
    error: null,
    viewMode: '2d',
    isChatOpen: false,
    isChatAvailable: false,
    isChatLoading: false,
    chatMessages: [],
    pendingSettings: null,
  })
}

/**
 * Create a mock DeviceInfo object
 */
export function createMockDevice(overrides: Partial<DeviceInfo> = {}): DeviceInfo {
  return {
    device_id: 'test-device-1',
    ...overrides,
    info: {
      name: 'RealSense D435',
      serial_number: '123456789',
      firmware_update_id: overrides.device_id ?? 'test-device-1',
      firmware_version: '5.16.0.1',
      usb_type_descriptor: '3.2',
      product_line: 'D400',
      ...overrides.info,
    },
  }
}

/**
 * Create a mock DeviceState object
 */
export function createMockDeviceState(device: DeviceInfo, overrides: Partial<DeviceState> = {}): DeviceState {
  return {
    device,
    sensors: [],
    controls: {},
    streamConfigs: [],
    sensorStreamingStatus: {},
    ...overrides,
  }
}

/** The SDK's stream_name for a stream without its own: its type, then its index if not 0 ("Infrared 1") */
export const streamName = (type: string, index = 0) =>
  type.split('_').map(w => w[0].toUpperCase() + w.slice(1)).join(' ') + (index ? ` ${index}` : '')

/**
 * Create a mock SensorInfo object
 */
export function createMockSensor(overrides: Partial<SensorInfo> = {}): SensorInfo {
  return {
    sensor_index: 0,
    name: 'Stereo Module',
    stream_profiles: [
      { stream_type: 'depth', stream_index: 0, format: 'z16', width: 640, height: 480, fps: 30, default: true, unique_id: 0, stream_name: 'Depth' },
    ],
    active_streams: [],
    ...overrides,
  }
}

/** The profiles a sensor status reports started, by type and index ("depth", "infrared-1"). */
export function startedProfiles(...keys: string[]): SupportedStreamProfile[] {
  return keys.map((key) => {
    const [stream_type, index] = key.split('-')
    return { stream_type, stream_index: Number(index ?? 0), format: 'z16', width: 640, height: 480, fps: 30, default: true,
      unique_id: 0, stream_name: streamName(stream_type, Number(index ?? 0)) }
  })
}

/**
 * Create a mock OptionInfo object
 */
export function createMockOption(overrides: Partial<OptionInfo> = {}): OptionInfo {
  return {
    option_id: 'exposure',
    name: optionLabel(overrides.option_id ?? 'exposure'),
    description: 'Depth Exposure (usec)',
    current_value: 8500,
    default_value: 8500,
    min_value: 1,
    max_value: 165000,
    step: 1,
    read_only: false,
    ...overrides,
  }
}

/**
 * Create a mock StreamConfig object
 */
export function createMockStreamConfig(overrides: Partial<StreamConfig> = {}): StreamConfig {
  return {
    sensor_index: 0,
    stream_type: 'depth',
    stream_name: streamName(overrides.stream_type ?? 'depth'),
    format: 'Z16',
    enable: true,
    resolution: { width: 640, height: 480 },
    framerate: 30,
    ...overrides,
  }
}

/**
 * Custom render function that wraps components with necessary providers
 */
export function renderWithProviders(
  ui: ReactElement,
  options?: RenderOptions & { initialStoreState?: Partial<ReturnType<typeof useAppStore.getState>> }
) {
  const { initialStoreState, ...renderOptions } = options || {}

  // Reset store first to ensure clean state
  resetStore()

  // Set initial store state if provided
  if (initialStoreState) {
    useAppStore.setState(initialStoreState as any)
  }

  function Wrapper({ children }: { children: ReactNode }) {
    return <>{children}</>
  }

  return {
    ...render(ui, { wrapper: Wrapper, ...renderOptions }),
    // Return store for assertions
    store: useAppStore,
  }
}

// Re-export everything from React Testing Library, but alias the wrapped
// `renderWithProviders` as `render` so tests that import `render` from this
// module get the version that honours `initialStoreState`. The explicit
// named export takes precedence over the one re-exported by `export *`.
export * from '@testing-library/react'
export { renderWithProviders as render }
