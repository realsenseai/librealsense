/**
 * The column count that shows the most picture, as the legacy viewer picks it (viewer.cpp
 * calc_layout): try every count, fit each stream into its cell at its own aspect ratio, and
 * keep the layout with the largest total picture area.
 */
export function bestColumns(aspects: number[], width: number, height: number): number {
  let best = 1
  let bestArea = -1
  for (let cols = 1; cols <= aspects.length; cols++) {
    const rows = Math.ceil(aspects.length / cols)
    const cellW = width / cols
    const cellH = height / rows
    const area = aspects.reduce((sum, a) => {
      const w = Math.min(cellW, cellH * a)
      return sum + w * (w / a)
    }, 0)
    if (area > bestArea) {
      bestArea = area
      best = cols
    }
  }
  return best
}
