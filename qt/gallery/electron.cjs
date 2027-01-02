// The same table as the gallery, made by the Electron app's own controls, to put next to it:
//   ui\node_modules\electron\dist\electron.exe qt\gallery\electron.cjs <folder> <scale> [theme...]
const fs = require('fs')
const path = require('path')
const { app, BrowserWindow } = require('electron')
const REPO = path.resolve(__dirname, '../..')
const UI = path.join(REPO, 'ui')
const esbuild = require(path.join(UI, 'node_modules/esbuild'))
const [folder, scale = '1', ...themes] = process.argv.slice(process.argv.indexOf(__filename) < 0 ? 2 : process.argv.indexOf(__filename) + 1)

const PAGE = `
import './src/styles/layers.css'
import React from 'react'
import { createRoot } from 'react-dom/client'
import { flushSync } from 'react-dom'
import '@fontsource/ibm-plex-mono/400.css'
import '@fontsource/ibm-plex-mono/600.css'
import './src/styles/legacy.css'
import './src/ui-kit/tokens.css'
import './src/ui-kit/motion.css'
import { resolveTheme, writeThemeToRoot } from './src/theming/runtime/applyTheme'
import { Button, IconButton, Toggle, Checkbox, TextField, Knob, NumberBox, Slider, Fader, syncCodec } from './src/ui-kit'
import { logScale } from './src/ui-kit/valueScale'
import { iconComponent } from './src/ui-kit/icons'
const number = (v) => (v === 'inf' ? Infinity : v === '-inf' ? -Infinity : v)
const make = ([kind, , p], state) => {
  const data = state === 'disabled' ? { disabled: true } : state === 'rest' ? {} : { 'data-state': state }
  const Glyph = p.icon && iconComponent(p.icon)
  if (['Knob', 'NumberBox', 'Slider', 'Fader'].includes(kind)) {
    const C = { Knob, NumberBox, Slider, Fader }[kind]
    const more = p.labels ? { codec: syncCodec(p.labels) } : p.curve === 2 ? { scale: logScale(p.from, p.to) } : { min: p.from, max: p.to }
    const own = Object.fromEntries(['label', 'caption', 'defaultValue', 'unit', 'bipolar', 'size', 'hideLabel', 'hideValue', 'minimal', 'width', 'fill'].filter((k) => k in p).map((k) => [k, p[k]]))
    return <C {...own} {...more} {...data} value={number(p.value)} formatOptions={p.plus ? { signed: true } : undefined} />
  }
  if (kind === 'Button') return <Button size={p.size} variant={p.kind} {...data}>{Glyph && <span className="glyph"><Glyph size={14} /></span>}{p.text}</Button>
  if (kind === 'IconButton') return <IconButton label={p.label} size={p.size} pressed={p.canBeOn ? !!p.on : undefined} tone={p.quiet ? 'quiet' : undefined} keyHint={p.keyHint} {...data}><Glyph /></IconButton>
  if (kind === 'Toggle') return <Toggle on={!!p.on} tone={p.quiet ? 'quiet' : undefined} glyph={Glyph && <Glyph />} glyphEnd={p.iconAtEnd} {...data}>{p.text}</Toggle>
  if (kind === 'CheckBox') return <Checkbox checked={!!p.on} indeterminate={!!p.mixed} disabled={state === 'disabled'} data-force={state}>{p.text}</Checkbox>
  return <TextField aria-label={p.label} defaultValue={p.text} placeholder={p.placeholder} invalid={p.invalid} mono={p.mono} size={p.size} disabled={state === 'disabled'} data-force={state} style={{ width: p.width }} />
}
window.draw = (rows, heights, top) => {
  let y = 0
  const cells = rows.flatMap((row, i) => {
    const at = y
    y += heights[i]
    return ['rest', 'hover', 'active', 'focus', 'disabled'].map((state, s) => (
      <div key={i + state} style={{ position: 'absolute', left: 200 + s * 130, top: at + 8, height: heights[i] - 16, display: 'flex' }}>{make(row, state)}</div>))
  })
  for (const e of [document.documentElement, document.body]) Object.assign(e.style, { height: 'auto', overflow: 'visible' })
  document.body.innerHTML = '<div id="page" style="position: absolute; left: 0; top: 0; width: 850px; height: ' + y + 'px; background: var(--ui-g1); color: var(--ui-ink); font-family: var(--ui-font); font-size: 12px"></div>'
  flushSync(() => createRoot(document.getElementById('page')).render(cells))
  return y
}
window.theme = (json) => { const r = resolveTheme(json); writeThemeToRoot(r.values, window.applied); window.applied = r.values; document.documentElement.dataset.themeRamp = r.ramp }
`

async function main() {
  const built = await esbuild.build({ stdin: { contents: PAGE, resolveDir: UI, loader: 'tsx' }, bundle: true, write: false, outdir: 'x', format: 'iife', jsx: 'automatic',
    define: { 'process.env.NODE_ENV': '"production"', 'import.meta.env': '{}' }, loader: { '.ttf': 'dataurl', '.woff': 'dataurl', '.woff2': 'dataurl', '.png': 'dataurl', '.svg': 'dataurl', '.cur': 'dataurl' } })
  const text = (end) => built.outputFiles.find((f) => f.path.endsWith(end)).text
  const window = new BrowserWindow({ show: false, width: 900, height: 900, webPreferences: { offscreen: true } })
  await window.loadURL('data:text/html,<!DOCTYPE html><body></body>')
  await window.webContents.insertCSS(text('.css'))
  const run = (code) => window.webContents.executeJavaScript(code)
  await run(text('.js') + ';0')
  const rows = JSON.parse(fs.readFileSync(path.join(__dirname, 'specimens.json'), 'utf8'))
  const heights = JSON.parse(fs.readFileSync(path.join(folder, 'heights.json'), 'utf8'))
  await run(`theme(${fs.readFileSync(path.join(UI, 'src/theming/shipped/xleth-default.json'), 'utf8')})`)
  const height = await run(`draw(${JSON.stringify(rows)}, ${JSON.stringify(heights)})`)
  await run('document.fonts.ready.then(() => Promise.all([400, 500, 600].map((w) => document.fonts.load(w + " 12px Barlow")))).then(() => 0)')
  window.webContents.setZoomFactor(Number(scale))  // as the app's own UI scale
  const tools = window.webContents.debugger
  tools.attach()
  const send = (method, params) => tools.sendCommand(method, params)
  await send('DOM.enable')
  await send('CSS.enable')
  const { root } = await send('DOM.getDocument', { depth: 0 })
  for (const [state, classes] of [['hover', ['hover']], ['active', ['hover', 'active']], ['focus', ['focus', 'focus-visible']]]) {
    const { nodeIds } = await send('DOM.querySelectorAll', { nodeId: root.nodeId, selector: `[data-force=${state}]` })
    for (const nodeId of nodeIds) await send('CSS.forcePseudoState', { nodeId, forcedPseudoClasses: classes })
  }
  await send('Emulation.setDeviceMetricsOverride', { width: Math.round(850 * scale), height: Math.round(height * scale), deviceScaleFactor: 1, mobile: false })
  for (const theme of themes.length ? themes : ['xleth-default']) {
    await run(`theme(${fs.readFileSync(path.join(UI, `src/theming/shipped/${theme}.json`), 'utf8')})`)
    const { data } = await send('Page.captureScreenshot', { format: 'png', clip: { x: 0, y: 0, width: Math.round(850 * scale), height: Math.round(height * scale), scale: 1 }, captureBeyondViewport: true })
    fs.writeFileSync(path.join(folder, `electron-${theme}-${Number(scale) * 100}.png`), Buffer.from(data, 'base64'))
  }
}
app.whenReady().then(main).then(() => app.exit(0), (error) => { console.error(error); app.exit(1) })
