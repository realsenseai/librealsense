import { describe, it, expect } from 'vitest'
import { bestColumns } from '../../../src/utils/streamLayout'

describe('bestColumns', () => {
  it('stacks two wide streams in a tall area', () => {
    expect(bestColumns([16 / 9, 16 / 9], 800, 1000)).toBe(1)
  })

  it('puts two wide streams side by side in a wide area', () => {
    expect(bestColumns([16 / 9, 16 / 9], 2000, 600)).toBe(2)
  })

  it('makes five streams 3 + 2 in a wide area, not 2 + 2 + 1', () => {
    expect(bestColumns(Array(5).fill(16 / 9), 1600, 700)).toBe(3)
  })

  it('shows a single stream alone', () => {
    expect(bestColumns([4 / 3], 1200, 800)).toBe(1)
  })
})
