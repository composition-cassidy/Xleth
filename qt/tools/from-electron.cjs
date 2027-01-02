// Takes what the Qt app shares with the Electron app out of its TypeScript, by running it in Electron's own browser:
//   src/theme/tokens.json   every theme colour name, and the grey ramps
//   src/theme/icons.json    the icons
//   tests/themes.json       what the Electron app makes of many theme files. The C++ loader must give the same
//
//   ui\node_modules\electron\dist\electron.exe qt\tools\from-electron.cjs          writes the three files
//   ... --check            writes nothing, fails if one of them is out of date
//   ... --own <folder>     also the theme files in that folder, into qt/build/themes-own.json (never in the repository)
//   ... --fuzz <count>     also that many made-up themes, into qt/build/themes-fuzz.json
const fs = require('fs')
const path = require('path')
const { app, BrowserWindow } = require('electron')
const REPO = path.resolve(__dirname, '../..')
const UI = path.join(REPO, 'ui')
const esbuild = require(path.join(UI, 'node_modules/esbuild'))
const option = (name) => { const i = process.argv.indexOf(name); return i < 0 ? null : process.argv[i + 1] }

const BUNDLE = `
import { TOKENS } from './src/theming/tokens/catalog'
import { RAMPS } from './src/theming/tokens/neutralRamp'
import { validateTheme } from './src/theming/schema/themeSchema'
import { migrateChrome } from './src/theming/runtime/chromeMigration'
import { resolveTheme, writeThemeToRoot } from './src/theming/runtime/applyTheme'
import { PHOSPHOR } from './src/ui-kit/icons/phosphor.generated'
import { CUSTOM } from './src/ui-kit/icons/custom'
import css from './src/ui-kit/tokens.css'
document.head.append(Object.assign(document.createElement('style'), { textContent: css }))
document.body.innerHTML = '<div style="color: rgb(1, 2, 3)"><p></p></div>'
const probe = document.querySelector('p')
const KIT = [...new Set(css.match(/--ui-(?!font|mute|radius|shadow|scrim)[a-z0-9-]+(?=:)/g))]
const colours = [...TOKENS.filter((t) => t.kind === 'color').map((t) => t.name), ...KIT]
const shadows = TOKENS.filter((t) => t.kind === 'shadow').map((t) => t.name)
const computed = (property, name, nothing) => {
  probe.style.cssText = property + ': var(' + name + ')'
  const value = getComputedStyle(probe).getPropertyValue(property)
  return value === nothing ? null : value
}
// The steps of ThemeLoader.loadActiveTheme, from the text of the file to the colours on the screen.
window.load = ({ text, shipped }) => {
  let theme
  try { theme = JSON.parse(text) } catch { return { valid: false } }
  if (!validateTheme(theme).valid) return { valid: false }
  if (!shipped) theme = migrateChrome(theme).theme
  let resolved
  try { resolved = resolveTheme(theme) } catch { return { valid: true, throws: true } }
  writeThemeToRoot(resolved.values, window.applied)
  window.applied = resolved.values
  const on = {}
  for (const name of colours) on[name] = computed('color', name, 'rgb(1, 2, 3)')
  for (const name of shadows) on[name] = getComputedStyle(document.documentElement).getPropertyValue(name).trim() === 'none' ? 'none' : computed('box-shadow', name, 'none')
  return { valid: true, ramp: resolved.ramp, values: resolved.values, on }
}
window.tokens = {
  tokens: TOKENS.map((t) => [t.name.slice(8), t.kind, t.capability, t.derivation.type, t.derivation.ref ?? t.derivation.value ?? '']),
  ramps: Object.fromEntries(Object.values(RAMPS).map((r) => [r.name, { base: r.base, steps: r.steps, semantic: r.semantic }])),
}
const prim = (p, sw) => '<path d="' + p.d + '" fill="' + (p.fill ? 'currentColor' : 'none') + '"' + (p.evenodd ? ' fill-rule="evenodd"' : '')
  + (p.stroke && sw > 0 ? ' stroke="currentColor" stroke-width="' + sw + '" stroke-linecap="round" stroke-linejoin="round"' + (p.dash ? ' stroke-dasharray="' + p.dash + '"' : '') : '') + '/>'
const custom = (c, prims) => '<g transform="translate(' + c.tf[1] + ' ' + c.tf[2] + ') scale(' + c.tf[0] + ')">' + prims.map((p) => prim(p, c.sw)).join('') + '</g>'
window.icons = Object.fromEntries([
  ...Object.entries(PHOSPHOR).map(([name, [regular, fill]]) => [name, [prim({ d: regular, fill: true }), prim({ d: fill, fill: true })]]),
  ...Object.entries(CUSTOM).map(([name, c]) => [name, [custom(c, c.regular), custom(c, c.fill)]]),
])
`

const theme = (tokens, more = {}) => ({ schemaVersion: 1, name: 'Made up', author: 'test', locked: false, tokens, derivationDetached: [], ...more })
const T = (tokens) => Object.fromEntries(Object.entries(tokens).map(([k, v]) => ['--theme-' + k, v]))
const stops = [{ color: '#112233', position: 0 }, { color: 'var(--theme-accent)', position: 100 }]
// What nobody's file has yet, but a file may have.
const MADE_UP = {
  'nothing but a name': theme({}),
  'no token list': { schemaVersion: 1, name: 'x' },
  'accent only': theme(T({ accent: '#E8943A' })),
  'short colours': theme(T({ accent: '#f0c', 'bg-surface': '#222', text: '#eee' })),
  'colours with alpha': theme(T({ accent: '#33CED680', 'bg-primary': '#10101080' })),
  'a light panel': theme(T({ 'bg-surface': '#F0F0F0', 'bg-primary': '#DDDDDD', text: '#111111' })),
  'just below light': theme(T({ 'bg-surface': '#A9A9A9' })),
  'just light': theme(T({ 'bg-surface': '#AAAAAA' })),
  'unknown ramp': theme(T({ 'bg-surface': '#F0F0F0' }), { ramp: 'sepia' }),
  'high contrast, own accent': theme(T({ accent: '#FFAA00' }), { ramp: 'hc' }),
  'coloured panels and ink': theme(T({ 'bg-primary': '#101830', 'bg-surface': '#1A2848', text: '#B0FFE0', accent: '#40FFB0' })),
  'the same, new model': theme(T({ 'bg-primary': '#101830', 'bg-surface': '#1A2848', text: '#B0FFE0', accent: '#40FFB0' }), { chromeModel: 2 }),
  'the same, locked': theme(T({ 'bg-primary': '#101830', 'bg-surface': '#1A2848', text: '#B0FFE0' }), { locked: true }),
  'locked said in words': theme(T({ 'bg-surface': '#1A2848' }), { locked: 'yes' }),
  'black and white': theme(T({ 'bg-primary': '#000000', 'bg-surface': '#000000', text: '#FFFFFF', accent: '#FFFFFF' })),
  'red accent, cyan fills': theme(T({ accent: '#FF0000', 'accent-bg-subtle': 'rgba(51, 206, 214, 0.08)', 'accent-bg-medium': 'rgba(51,206,214,0.1)' })),
  'cyan accent, cyan fills': theme(T({ accent: '#33CED6', 'accent-bg-subtle': 'rgba(51, 206, 214, 0.2)' })),
  'detached with a value': theme(T({ 'bg-hover': '#ABCDEF', 'text-muted': '#777777' }), { derivationDetached: ['--theme-bg-hover', '--theme-text-muted'] }),
  'detached without a value': theme({}, { derivationDetached: ['--theme-bg-hover', '--theme-ui-g3'] }),
  'unknown names': theme(T({ 'not-a-token': '#123456' }), { derivationDetached: ['--theme-not-a-token', '--theme-warning'] }),
  'rgb and hsl': theme(T({ warning: 'rgb(300, 20, 7)', success: 'hsl(120, 50%, 25%)', info: 'hsla(200.5, 10.5%, 50%, 0.35)', 'bg-hover': 'rgba(1,2,3,.5)' })),
  'references': theme(T({ 'bg-hover': 'var(--theme-accent)', 'bg-active': 'var( --theme-nowhere , #070809)', warning: 'var(--theme-nowhere)', success: 'var(--theme-info)', info: 'var(--theme-success)' })),
  'an own base colour as rgb()': theme(T({ accent: 'rgb(10, 20, 30)' })),
  'an own base colour as a reference': theme(T({ accent: 'var(--theme-text)' })),
  'gradients': theme(T({
    'mixer-meter-fill': { type: 'linear-gradient', angle: 12.5, stops: [{ color: '#111111', position: -5 }, { color: '#222222', position: 33.333333333333336 }, { color: '#333333', position: 1e9 }] },
    'bg-hover': { type: 'linear-gradient', stops },
    'bg-active': { type: 'radial-gradient', shape: 'circle', size: 'closest-side', position: '20% 30%', stops },
    'bg-elevated': { type: 'conic-gradient', angle: 0.0000001, position: 'center', stops },
    'bg-tertiary': { type: 'conic-gradient', stops },
  })),
  'gradient where none may be': theme({ '--theme-ui-g3': { type: 'linear-gradient', angle: 0, stops } }),
  'round gradient where only straight ones may be': theme({ '--theme-mixer-meter-fill': { type: 'radial-gradient', stops } }),
  'gradient with one stop': theme({ '--theme-bg-hover': { type: 'linear-gradient', angle: 0, stops: stops.slice(1) } }),
  'gradient with a bad colour': theme({ '--theme-bg-hover': { type: 'linear-gradient', angle: 0, stops: [{ color: 'red', position: 0 }, ...stops] } }),
  'gradient with a bad position': theme({ '--theme-bg-hover': { type: 'linear-gradient', angle: 0, stops: [{ color: '#000', position: '5' }, ...stops] } }),
  'sizes, times and opacity': theme(T({ 'panel-padding-compact': '-1.5em', 'chrome-transition-fast': '150ms ease-out', 'chrome-unfocused-opacity': '.5' })),
  'bad size': theme(T({ 'panel-padding-compact': '8 px' })),
  'bad time': theme(T({ 'chrome-transition-fast': '150' })),
  'bad opacity': theme(T({ 'chrome-unfocused-opacity': '1.5' })),
  'shadows': theme(T({
    'depth-hard-shadow': '4px 5px 0 #00000080', 'depth-floating-shadow': 'inset 1px -2px 3.5px 4px rgba(1,2,3,0.5), 0 0 1px var(--theme-accent)',
    'depth-top-light-bevel': '#FF0000 1px 2px', 'depth-accent-ring': '1px 1px 2px red',
  })),
  'empty shadow': theme(T({ 'depth-hard-shadow': ' ' })),
  'colour by name': theme(T({ accent: 'red' })),
  'colour with a line break': theme(T({ accent: '#FF0000\n' })),
  'value is a number': theme(T({ accent: 5 })),
  'name without --theme-': theme({ '--accent': '#FF0000' }),
  'newer file': theme(T({ accent: '#FF0000' }), { schemaVersion: 7 }),
  'version as text': theme({}, { schemaVersion: '1' }),
  'no name': theme({}, { name: '' }),
  'tokens as a list': theme([]),
  'tokens as a full list': theme(['#FF0000']),
  'tokens null': theme(null),
  'detached is not a list': theme({}, { derivationDetached: {} }),
  'detached null': theme({}, { derivationDetached: null }),
  'detached holds a number': theme({}, { derivationDetached: [5] }),
  'detached base colour': theme({}, { derivationDetached: ['--theme-accent'] }),
  'a list, not a theme': [],
}

// The same made-up themes every time.
function fuzz(count) {
  let seed = 1
  const next = () => (seed = (seed * 16807) % 2147483647) / 2147483647
  const hex = () => '#' + Math.floor(next() * 0x1000000).toString(16).padStart(6, '0')
  const grey = () => '#' + Math.floor(next() * 256).toString(16).padStart(2, '0').repeat(3)
  return Object.fromEntries(Array.from({ length: count }, (_, i) => [`made up ${i}`, theme(
    T(Object.fromEntries(['bg-primary', 'bg-surface', 'accent', 'text', 'danger'].filter(() => next() < 0.8).map((k) => [k, next() < 0.3 ? grey() : hex()]))),
    { ramp: [undefined, 'dark', 'light', 'hc'][Math.floor(next() * 4)], chromeModel: next() < 0.5 ? 2 : undefined, derivationDetached: undefined })]))
}

const read = (file) => fs.readFileSync(path.join(REPO, file), 'utf8').replace(/\r\n/g, '\n')
const lines = (o) => `{\n${Object.entries(o).map(([k, v]) => `${JSON.stringify(k)}: ${Array.isArray(v) && Array.isArray(v[0]) ? `[\n${v.map((x) => JSON.stringify(x)).join(',\n')}\n]` : JSON.stringify(v)}`).join(',\n')}\n}\n`

async function main() {
  const built = await esbuild.build({ stdin: { contents: BUNDLE, resolveDir: UI, loader: 'ts' }, bundle: true, write: false, format: 'iife', loader: { '.css': 'text' } })
  const window = new BrowserWindow({ show: false })
  await window.loadURL('data:text/html,<body></body>')
  const run = (code) => window.webContents.executeJavaScript(code)
  await run(built.outputFiles[0].text + ';0')

  const all = async (cases) => {
    const first = await run(`load(${JSON.stringify({ text: read('ui/src/theming/shipped/xleth-default.json'), shipped: true })})`)
    const out = []
    for (const one of cases) {
      const r = await run(`load(${JSON.stringify({ text: one.text ?? read(one.path), shipped: !!one.shipped })})`)
      const changed = (now, then) => Object.fromEntries(Object.entries(now ?? {}).filter(([name, value]) => value !== then[name]))
      out.push({ ...one, ...r, ...(out.length && r.values ? { values: changed(r.values, first.values), on: changed(r.on, first.on) } : {}) })  // only what differs from the first
    }
    return out
  }
  const shipped = ['default', 'light', 'warm', 'cool', 'high-contrast'].map((n) => ({ name: `xleth-${n}`, path: `ui/src/theming/shipped/xleth-${n}.json`, shipped: true }))
  const old = ['legacyAppearanceTheme', 'oldCustomTheme', 'oldCyanTheme'].map((n) => ({ name: n, path: `ui/src/theming/__tests__/fixtures/${n}.json` }))
  const texts = (o) => Object.entries(o).map(([name, t]) => ({ name, text: typeof t === 'string' ? t : JSON.stringify(t) }))
  const files = {
    'qt/src/theme/tokens.json': lines(await run('tokens')),
    'qt/src/theme/icons.json': lines(await run('icons')),
    'qt/tests/themes.json': lines({ cases: 0, ...Object.fromEntries((await all([...shipped, ...old, ...texts(MADE_UP)])).map((c) => [c.name, c])) }).replace('"cases": 0,\n', ''),
  }
  let stale = 0
  for (const [name, text] of Object.entries(files)) {
    if (!process.argv.includes('--check')) { fs.mkdirSync(path.dirname(path.join(REPO, name)), { recursive: true }); fs.writeFileSync(path.join(REPO, name), text); continue }
    if (!fs.existsSync(path.join(REPO, name)) || read(name) !== text) { console.error(`${name} is out of date: run qt/tools/from-electron.cjs`); stale = 1 }
  }
  const more = async (name, cases) => fs.writeFileSync(path.join(REPO, 'qt/build', name), lines(Object.fromEntries((await all([shipped[0], ...cases])).map((c) => [c.name, c]))))
  const own = option('--own')
  if (own) await more('themes-own.json', fs.readdirSync(own).filter((f) => f.endsWith('.json')).map((f) => ({ name: f, text: fs.readFileSync(path.join(own, f), 'utf8') })))
  if (option('--fuzz')) await more('themes-fuzz.json', texts(fuzz(Number(option('--fuzz')))))
  return stale
}
app.whenReady().then(main).then((code) => app.exit(code), (error) => { console.error(error); app.exit(1) })
