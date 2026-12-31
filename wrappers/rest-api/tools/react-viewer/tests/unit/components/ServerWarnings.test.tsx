// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import { describe, it, expect } from 'vitest'
import { screen } from '@testing-library/react'
import userEvent from '@testing-library/user-event'
import { ServerWarnings } from '@/components/ServerWarnings'
import { render } from '../../utils/test-utils'

describe('ServerWarnings', () => {
  it("shows the server's warnings until dismissed", async () => {
    render(<ServerWarnings />, { initialStoreState: { health: { sdk_version: '2.59.2', warnings: ['Debug SDK build'] } } })
    expect(screen.getByRole('alert')).toHaveTextContent('Debug SDK build')

    await userEvent.click(screen.getByTitle('Dismiss'))
    expect(screen.queryByRole('alert')).not.toBeInTheDocument()
  })
})
