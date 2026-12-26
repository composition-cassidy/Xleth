// ─── painterShared.js ───────────────────────────────────────────────────────
// What the dynamics painters (compressor, limiter, multiband, transient) do the same
// way: bucket collection, column layout, smoothing, and the envelope strokes and fills.

export function finiteOr(value, fallback) {
  return Number.isFinite(value) ? value : fallback
}

export function clamp(value, min, max) {
  return Math.min(max, Math.max(min, value))
}

export function collectBuckets(source) {
  if (!source) return []
  if (Array.isArray(source)) return source.filter(Boolean)
  if (typeof source.forEachInOrder !== 'function' || !source.count) return []

  const buckets = []
  source.forEachInOrder((bucket) => {
    if (bucket) buckets.push(bucket)
  })
  return buckets
}

export function maxColumnsForWidth(plotWidth, columnWidth) {
  const width = Math.max(1, Math.floor(finiteOr(plotWidth, 1)))
  const columnWidthPx = Math.max(1, columnWidth)
  return Math.max(1, Math.min(width, Math.ceil(width / columnWidthPx)))
}

export function assignColumnX(columns, plotWidth, maxColumns) {
  const width = Math.max(1, Math.floor(finiteOr(plotWidth, 1)))
  if (columns.length === 0) return columns
  if (columns.length === 1) {
    columns[0].x = width - 1
    return columns
  }

  const stepPx = maxColumns <= 1 ? 1 : (width - 1) / Math.max(1, maxColumns - 1)
  const startX = Math.max(0, width - 1 - stepPx * (columns.length - 1))
  for (let i = 0; i < columns.length; i++) {
    columns[i].x = Math.round(startX + i * stepPx)
  }
  return columns
}

export function smoothRisingFalling(previous, current, attack, release, peakHold = 0) {
  const safeCurrent = finiteOr(current, finiteOr(previous, 0))
  if (!Number.isFinite(previous)) return safeCurrent
  const rising = safeCurrent > previous
  const alpha = rising ? attack : release
  const smoothed = previous + (safeCurrent - previous) * alpha
  if (rising && peakHold > 0) return Math.max(smoothed, safeCurrent - peakHold)
  return smoothed
}

export function strokeLinePath(ctx, columns, yForColumn, color, lineWidth, alpha = 1) {
  if (!columns || columns.length === 0) return
  ctx.save()
  ctx.globalAlpha = alpha
  ctx.strokeStyle = color
  ctx.lineWidth = lineWidth
  ctx.beginPath()
  ctx.moveTo(columns[0].x, yForColumn(columns[0]))
  if (columns.length === 1) {
    ctx.lineTo(columns[0].x + 0.5, yForColumn(columns[0]))
  } else if (typeof ctx.quadraticCurveTo === 'function' && columns.length > 2) {
    for (let i = 1; i < columns.length - 1; i++) {
      const cur = columns[i]
      const next = columns[i + 1]
      const midX = (cur.x + next.x) * 0.5
      const midY = (yForColumn(cur) + yForColumn(next)) * 0.5
      ctx.quadraticCurveTo(cur.x, yForColumn(cur), midX, midY)
    }
    const last = columns[columns.length - 1]
    ctx.lineTo(last.x, yForColumn(last))
  } else {
    for (let i = 1; i < columns.length; i++) {
      ctx.lineTo(columns[i].x, yForColumn(columns[i]))
    }
  }
  ctx.stroke()
  ctx.restore()
}

export function fillLevelEnvelope(ctx, columns, h, yForColumn, color, alpha) {
  if (!columns || columns.length === 0) return
  ctx.save()
  ctx.globalAlpha = alpha
  ctx.fillStyle = color
  ctx.beginPath()
  ctx.moveTo(columns[0].x, h)
  ctx.lineTo(columns[0].x, yForColumn(columns[0]))
  for (let i = 1; i < columns.length; i++) {
    ctx.lineTo(columns[i].x, yForColumn(columns[i]))
  }
  ctx.lineTo(columns[columns.length - 1].x, h)
  ctx.closePath()
  ctx.fill()
  ctx.restore()
}
