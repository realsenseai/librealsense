import { useState } from 'react'
import { useAppStore } from '../store'

/**
 * Dismissible banner for server-side environment warnings reported by
 * GET /health (e.g. the server is running a Debug SDK build with degraded
 * streaming performance).
 */
export function ServerWarnings() {
  const warnings = useAppStore((s) => s.health?.warnings) ?? []
  const [dismissed, setDismissed] = useState(false)

  if (dismissed || warnings.length === 0) return null

  return (
    <div
      role="alert"
      className="bg-amber-500/15 border-b border-amber-500/40 text-amber-300 text-sm px-4 py-2 flex items-start gap-2"
    >
      <span aria-hidden className="mt-0.5">⚠</span>
      <div className="flex-1">
        {warnings.map((w, i) => (
          <div key={i}>{w}</div>
        ))}
      </div>
      <button
        type="button"
        onClick={() => setDismissed(true)}
        title="Dismiss"
        className="text-amber-300/70 hover:text-amber-200 px-1"
      >
        ✕
      </button>
    </div>
  )
}
