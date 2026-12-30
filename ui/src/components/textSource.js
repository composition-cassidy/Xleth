// Text pictures: one drawing function for the dialog's preview and for the image
// that is saved (electron-main/still-media.js writes it and keeps the settings,
// the "recipe", inside the file).

export const MAX_TEXT_LENGTH = 2000

// A new text on a frame `height` pixels tall.
export const textDefaults = (height) => ({
  text: '', font: 'Arial', size: Math.max(4, Math.round(height / 9)), bold: true, italic: false,
  align: 'center', color: '#ffffffff',
  outlineColor: '#000000ff', outlineWidth: Math.round(height / 180),
  shadow: false, shadowColor: '#00000099', shadowDistance: Math.round(height / 135),
})

export const cssFont = (r) =>
  `${r.italic ? 'italic ' : ''}${r.bold ? 'bold ' : ''}${r.size}px "${r.font}", sans-serif`

function paintText(ctx, width, height, r) {
  ctx.font = cssFont(r)
  ctx.textBaseline = 'middle'
  ctx.textAlign = r.align
  const lines = r.text.split('\n')
  const lineHeight = r.size * 1.2
  // The block sits in the middle of the frame; alignment is within the block.
  const block = Math.max(...lines.map((line) => ctx.measureText(line).width))
  const x = r.align === 'left' ? (width - block) / 2 : r.align === 'right' ? (width + block) / 2 : width / 2
  const top = (height - lines.length * lineHeight) / 2
  const each = (method) => lines.forEach((line, i) => ctx[method](line, x, top + (i + 0.5) * lineHeight))

  ctx.fillStyle = r.color
  if (!r.outlineWidth) { each('fillText'); return }
  ctx.strokeStyle = r.outlineColor
  ctx.lineWidth = r.outlineWidth * 2 // the inner half ends up under the letters
  ctx.lineJoin = 'round'
  each('strokeText')
  // Cut the letters out of the outline and add the fill into the hole: no seam,
  // and a see-through fill shows what is behind the text, not the outline.
  ctx.globalCompositeOperation = 'destination-out'
  ctx.fillStyle = '#000000'
  each('fillText')
  ctx.globalCompositeOperation = 'lighter'
  ctx.fillStyle = r.color
  each('fillText')
  ctx.globalCompositeOperation = 'source-over'
}

// Draws the recipe in the middle of a clear canvas the size of the video frame.
// Text that does not fit is cut off, never shrunk.
export function drawText(canvas, r) {
  const ctx = canvas.getContext('2d')
  if (!ctx) return
  const { width, height } = canvas
  ctx.clearRect(0, 0, width, height)
  if (!r.shadow) { paintText(ctx, width, height, r); return }
  // The shadow is of the finished letters and outline together.
  const layer = document.createElement('canvas')
  layer.width = width
  layer.height = height
  paintText(layer.getContext('2d'), width, height, r)
  ctx.save()
  ctx.shadowColor = r.shadowColor
  ctx.shadowOffsetX = r.shadowDistance
  ctx.shadowOffsetY = r.shadowDistance
  ctx.drawImage(layer, 0, 0)
  ctx.restore()
}

export const loadFont = async (r) => {
  await document.fonts?.load(cssFont(r), r.text || ' ').catch(() => {})
}

// The picture as straight-alpha RGBA, ready for project.createTextMedia.
export async function renderText(recipe, width, height) {
  await loadFont(recipe)
  const canvas = document.createElement('canvas')
  canvas.width = width
  canvas.height = height
  drawText(canvas, recipe)
  return canvas.getContext('2d').getImageData(0, 0, width, height).data
}

// ── Fonts ────────────────────────────────────────────────────────────────────

// Offered when Windows will not list what is installed.
export const COMMON_FONTS = [
  'Arial', 'Arial Black', 'Bahnschrift', 'Calibri', 'Cambria', 'Comic Sans MS', 'Consolas', 'Courier New',
  'Georgia', 'Impact', 'Segoe UI', 'Tahoma', 'Times New Roman', 'Trebuchet MS', 'Verdana',
]

let listed = null

// Installed font families, or null when they cannot be listed. Call it soon
// after a click: queryLocalFonts() wants one.
export async function installedFonts() {
  if (!listed) {
    const fonts = await window.queryLocalFonts?.().catch(() => [])
    const families = [...new Set((fonts ?? []).map((f) => f.family))]
      .filter((name) => !/["\\]/.test(name))
      .sort((a, b) => a.localeCompare(b))
    if (families.length) listed = families
  }
  return listed
}

// A font that is not installed is drawn in the fallback, so it measures like it.
export function isFontInstalled(name) {
  const ctx = document.createElement('canvas').getContext('2d')
  if (!ctx) return true
  const width = (family) => {
    ctx.font = `72px ${family}`
    return ctx.measureText('mmmmmmmmmmwwwwwlli10OQ@').width
  }
  return ['monospace', 'serif'].some((fallback) => width(`"${name}", ${fallback}`) !== width(fallback))
}
