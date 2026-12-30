import { useEffect, useRef, useState } from 'react'
import { Button, Checkbox, Dialog, NumberBox, SegmentedControl, Select, Slider, TextField } from '../ui-kit'
import ColourSwatch, { hexToRgb, rgbToHex } from './devices/video/ColourSwatch.jsx'
import {
  COMMON_FONTS, MAX_TEXT_LENGTH, drawText, installedFonts, isFontInstalled, loadFont, textDefaults,
} from './textSource.js'
import styles from './GeneratedMediaDialog.module.css'

const KINDS = [
  { value: 'solid', label: 'Solid colour', hint: 'One flat colour filling the frame.' },
  { value: 'gradient', label: 'Gradient', hint: 'A blend between two colours.' },
  { value: 'text', label: 'Text', hint: 'Words on a transparent frame. You can edit them later.' },
]

const ALIGNMENTS = [
  { value: 'left', label: 'Left' },
  { value: 'center', label: 'Centre' },
  { value: 'right', label: 'Right' },
]

const DIRECTIONS = [
  { value: 'horizontal', label: 'Left to right' },
  { value: 'vertical', label: 'Top to bottom' },
  { value: 'diagonal', label: 'Diagonal' },
  { value: 'radial', label: 'Radial' },
]

// #rrggbb + opacity 0..100 -> #rrggbbaa (what still-media.js parses).
const withAlpha = (hex, opacity) => hex + Math.round(opacity * 2.55).toString(16).padStart(2, '0')
const splitAlpha = (rgba) => ({ hex: rgba.slice(0, 7), opacity: Math.round(parseInt(rgba.slice(7), 16) / 2.55) })
const formatPercent = (v) => `${Math.round(v)}%`
const formatPixels = (v) => `${Math.round(v)} px`

// CSS twin of the BMP the main process draws (still-media.js renderGenerated).
// CSS blends gradients premultiplied too, so a fade to transparent matches.
function previewBackground({ kind, color, from, to, direction }) {
  if (kind === 'solid') return color
  if (direction === 'radial') return `radial-gradient(circle farthest-side, ${from}, ${to})`
  const angle = { horizontal: '90deg', vertical: '180deg', diagonal: '135deg' }[direction]
  return `linear-gradient(${angle}, ${from}, ${to})`
}

/**
 * New solid colour, gradient or text source. `onCreate(spec)` gets
 * { kind, color }, { kind, from, to, direction } with #rrggbb colours, or
 * { kind: 'text', recipe, width, height }. `frame` is the project's video size.
 * With `edit` ({ recipe }) the dialog changes an existing text.
 */
export default function GeneratedMediaDialog({
  onCreate, onClose, busy = false, edit = null, frame = { width: 1920, height: 1080 },
}) {
  const [kind, setKind] = useState(edit ? 'text' : 'solid')
  const [recipe, setRecipe] = useState(() => edit?.recipe ?? textDefaults(frame.height))
  const [families, setFamilies] = useState(undefined) // null: Windows would not list them
  const canvasRef = useRef(null)
  const isText = kind === 'text'
  const set = (patch) => setRecipe((r) => ({ ...r, ...patch }))

  useEffect(() => {
    if (isText) installedFonts().then(setFamilies)
  }, [isText])

  useEffect(() => {
    if (!isText) return undefined
    let stale = false
    loadFont(recipe).then(() => {
      if (!stale && canvasRef.current) drawText(canvasRef.current, recipe)
    })
    return () => { stale = true }
  }, [isText, recipe, frame.width, frame.height])

  // The font the text was made with, when this PC does not have it.
  const [missingFont] = useState(() => (edit && !isFontInstalled(edit.recipe.font) ? edit.recipe.font : null))
  // Each colour is { hex: '#rrggbb', opacity: 0..100 }.
  const [color, setColor] = useState({ hex: '#000000', opacity: 100 })
  const [from, setFrom] = useState({ hex: '#000000', opacity: 100 })
  const [to, setTo] = useState({ hex: '#ffffff', opacity: 100 })
  const [direction, setDirection] = useState('horizontal')
  const rgba = (c) => withAlpha(c.hex, c.opacity)
  const spec = isText
    ? { kind, recipe, width: frame.width, height: frame.height }
    : kind === 'solid'
      ? { kind, color: rgba(color) }
      : { kind, from: rgba(from), to: rgba(to), direction }
  const ready = !busy && (!isText || (recipe.text.trim() !== '' && recipe.font.trim() !== ''))
  const create = () => ready && onCreate(spec)
  const swatch = (label, c, onColour, disabled = busy) => (
    <div className={styles.colour}>
      <ColourSwatch label={label} rgb={hexToRgb(c.hex)} onCommit={(rgb) => onColour({ ...c, hex: rgbToHex(rgb) })} disabled={disabled} />
      <Slider
        label={`${label} opacity`} min={0} max={100} defaultValue={100} step={1}
        value={c.opacity} format={formatPercent} disabled={disabled}
        onChange={(v) => onColour({ ...c, opacity: v })} onCommit={(v) => onColour({ ...c, opacity: v })}
        hint={`${label} opacity: 0% is fully transparent`}
      />
      <span className={styles.readout}>{formatPercent(c.opacity)}</span>
    </div>
  )
  const textSwatch = (label, key, disabled) =>
    swatch(label, splitAlpha(recipe[key]), (c) => set({ [key]: withAlpha(c.hex, c.opacity) }), disabled)
  const pixels = (label, key, min, max) => (
    <NumberBox
      label={label} min={min} max={max} step={1} width={150} disabled={busy}
      value={recipe[key]} defaultValue={textDefaults(frame.height)[key]} format={formatPixels}
      onChange={(v) => set({ [key]: Math.round(v) })} onCommit={(v) => set({ [key]: Math.round(v) })}
    />
  )
  // The text's own font stays in the list, installed or not.
  const names = families ?? (families === null ? COMMON_FONTS : [])
  const fontOptions = (names.includes(recipe.font) ? names : [recipe.font, ...names])
    .map((name) => ({ value: name, label: name }))

  return (
    <Dialog
      title={edit ? 'Edit text' : isText ? 'New text' : 'New colour source'}
      width={isText ? 'md' : 'sm'}
      onClose={busy ? undefined : onClose}
      onEnter={create}
      actions={
        <>
          <Button size="lg" onClick={onClose} disabled={busy}>Cancel</Button>
          <Button size="lg" variant="primary" onClick={create} disabled={!ready} data-autofocus={edit ? undefined : true}>
            {edit ? (busy ? 'Saving…' : 'Save') : busy ? 'Adding…' : 'Add to project'}
          </Button>
        </>
      }
    >
      <div className={styles.body}>
        {!edit && <SegmentedControl size="sm" label="Kind" options={KINDS} value={kind} onChange={setKind} />}
        {isText ? (
          <canvas
            ref={canvasRef}
            className={styles.textPreview}
            width={frame.width}
            height={frame.height}
            style={{ '--frame': frame.width / frame.height }}
            aria-label="Text preview"
          />
        ) : (
          <div className={styles.preview} aria-hidden="true">
            <div className={styles.previewFill} style={{ background: previewBackground(spec) }} />
          </div>
        )}
        {missingFont && (
          <p className={styles.warning} role="alert">
            The font “{missingFont}” is not installed on this PC. The picture keeps it until you save;
            saving draws the text again in another font.
          </p>
        )}
        {isText && (
          <>
            <textarea
              className={styles.textInput}
              aria-label="Text"
              placeholder="Type your text"
              rows={3}
              maxLength={MAX_TEXT_LENGTH}
              spellCheck={false}
              value={recipe.text}
              disabled={busy}
              onChange={(e) => set({ text: e.target.value })}
              data-autofocus={edit ? true : undefined}
            />
            <div className={styles.row}>
              <Select ariaLabel="Font" width={220} options={fontOptions} value={recipe.font} onChange={(font) => set({ font })} disabled={busy} />
              {pixels('Size', 'size', 4, 1000)}
              <Checkbox checked={recipe.bold} onChange={(bold) => set({ bold })} disabled={busy}>Bold</Checkbox>
              <Checkbox checked={recipe.italic} onChange={(italic) => set({ italic })} disabled={busy}>Italic</Checkbox>
            </div>
            {families === null && (
              <TextField
                label="Font name" placeholder="Or type a font name" maxLength={100} disabled={busy}
                value={recipe.font} onChange={(v) => set({ font: v.replace(/["\\]/g, '') })}
              />
            )}
            <SegmentedControl size="sm" label="Alignment" options={ALIGNMENTS} value={recipe.align} onChange={(align) => set({ align })} />
          </>
        )}
        <div className={styles.swatches}>
          {isText ? (
            <>
              {textSwatch('Text colour', 'color')}
              {textSwatch('Outline colour', 'outlineColor')}
              {textSwatch('Shadow colour', 'shadowColor', busy || !recipe.shadow)}
            </>
          ) : kind === 'solid'
            ? swatch('Colour', color, setColor)
            : <>{swatch('From', from, setFrom)}{swatch('To', to, setTo)}</>}
        </div>
        {isText && (
          <div className={styles.row}>
            {pixels('Outline width', 'outlineWidth', 0, 100)}
            <Checkbox checked={recipe.shadow} onChange={(shadow) => set({ shadow })} disabled={busy}>Shadow</Checkbox>
            {recipe.shadow && pixels('Shadow distance', 'shadowDistance', 0, 200)}
          </div>
        )}
        {kind === 'gradient' && (
          <SegmentedControl size="sm" label="Direction" options={DIRECTIONS} value={direction} onChange={setDirection} />
        )}
      </div>
    </Dialog>
  )
}
