// Guard: every cursor comes from ui-kit/cursors.css. A bare keyword brings back the Windows cursor, a
// misspelt name shows no cursor change at all, and neither fails anywhere else.
import fs from 'node:fs'
import path from 'node:path'
import { describe, expect, it } from 'vitest'

const SRC = path.resolve(__dirname, '..', '..')
const SHEET = path.join(SRC, 'ui-kit', 'cursors.css')
const sheet = fs.readFileSync(SHEET, 'utf8')
const defined = new Set([...sheet.matchAll(/--cursor-([\w-]+):/g)].map((m) => m[1]))

const files = fs.readdirSync(SRC, { recursive: true })
  .map((f) => path.join(SRC, f))
  .filter((f) => /\.(css|jsx?|tsx?)$/.test(f) && !/\.test\./.test(f) && f !== SHEET)
const sources = files.map((f) => [path.relative(SRC, f), fs.readFileSync(f, 'utf8').replace(/\/\*[\s\S]*?\*\//g, '')])

describe('cursor set', () => {
  it('is the only source of cursors', () => {
    const keyword = `(?:${[...defined, 'auto', 'none', 'wait', 'progress', 'zoom-in', 'zoom-out', 'all-scroll', 'cell', 'alias', 'no-drop'].join('|')})`
    const css = new RegExp(`(?<![\\w-])cursor:\\s*${keyword}\\s*[;}!]`, 'g')
    // `style.cursor = …`, `cursor: …` and `setCursor(…)` up to the next comma. `(?! \?)` skips `x === 'move' ?`.
    const js = new RegExp(`(?:style\\.cursor\\s*=|\\bcursor:|setCursor\\()[^,\\n]*(?<!=== )'${keyword}'(?!\\s*\\?)`, 'g')
    const bare = sources.flatMap(([f, text]) => (text.match(f.endsWith('.css') ? css : js) ?? []).map((m) => `${f}: ${m}`))
    expect(bare).toEqual([])
  })

  it('defines every cursor that is used', () => {
    const missing = sources.flatMap(([f, text]) => [...text.matchAll(/var\(--cursor-([\w-]+)\)/g)]
      .filter((m) => !defined.has(m[1])).map((m) => `${f}: ${m[1]}`))
    expect(missing).toEqual([])
  })

  it('has every image, small enough for Vite to inline (see the note in cursors.css)', () => {
    const urls = [...sheet.matchAll(/url\("([^"]+)"\)/g)].map((m) => path.resolve(path.dirname(SHEET), m[1]))
    expect(urls).toHaveLength(defined.size * 3)
    expect(urls.filter((u) => fs.statSync(u).size >= 4096)).toEqual([])
  })
})
