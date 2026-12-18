import { useCallback, useEffect, useRef, useState } from 'react'
import { createPortal } from 'react-dom'
import { Button, Checkbox, NumberBox, SectionHeader, Toggle, THIN_SPACE } from '../../ui-kit'
import { timelineEvents } from '../../timelineEvents.js'
import useLayerToolStore from '../../stores/useLayerToolStore.js'
import VideoCanvasSettingsPopover from '../timeline/VideoCanvasSettingsPopover.jsx'
import MasterFxSection from '../masterFx/MasterFxSection.jsx'
import { autoArrange, getTrackPlacement } from '../timeline/trackPlacement.js'
import { fitGrid } from '../../lensRoam/freeLayers.js'
import { playheadTick } from '../../lensRoam/useLensRoam.js'
import { isTrailClone } from '../../clones/cloneModel.js'
import styles from './LayerToolsRail.module.css'
import { iconComponent } from '../../ui-kit/icons'

const IcMagnet = iconComponent('magnet')
const IcGridNine = iconComponent('grid-nine')

const GAP_MAX = 50
const DEFAULT_LAYOUT = {
  columns: 3, rows: 3, slots: [], fullscreenLayers: [],
  previewFps: 30, gapScale: 0,
  canvasWidth: 1920, canvasHeight: 1080, canvasAspectRatio: '16:9',
}

const intFormat = (x) => String(Math.round(x))
const parseInt10 = (text) => {
  const n = parseInt(String(text), 10)
  return Number.isFinite(n) ? n : null
}

/**
 * The layer tools rail, right of the picture: Auto-arrange (lay the layers out
 * as a collage, by writing their Track Motion), the magnet and its snap
 * settings, and the project canvas.
 */
export default function LayerToolsRail() {
  const snapEnabled     = useLayerToolStore((s) => s.snapEnabled)
  const setSnapEnabled  = useLayerToolStore((s) => s.setSnapEnabled)
  const gridSpacing     = useLayerToolStore((s) => s.gridSpacing)
  const setGridSpacing  = useLayerToolStore((s) => s.setGridSpacing)
  const rotationStep    = useLayerToolStore((s) => s.rotationStep)
  const setRotationStep = useLayerToolStore((s) => s.setRotationStep)
  const arrange         = useLayerToolStore((s) => s.arrange)
  const setArrange      = useLayerToolStore((s) => s.setArrange)

  const [layout, setLayout] = useState(DEFAULT_LAYOUT)
  const [tracks, setTracks] = useState([])
  const [busy, setBusy] = useState(false)
  // { right, bottom } of the canvas button while its popover is open. The
  // popover is portalled to <body> and fixed under the button, because the rail
  // scrolls and clips: an absolutely positioned popover would be cut off.
  const [popoverAnchor, setPopoverAnchor] = useState(null)
  const canvasTriggerRef = useRef(null)

  const refresh = useCallback(async () => {
    try {
      const [l, t] = await Promise.all([
        window.xleth?.timeline?.getGridLayout?.(),
        window.xleth?.timeline?.getTracks?.(),
      ])
      if (l) setLayout(l)
      if (Array.isArray(t)) setTracks(t)
    } catch (e) {
      console.error('[LayerTools] refresh failed:', e)
    }
  }, [])

  useEffect(() => {
    refresh()
    timelineEvents.addEventListener('timeline-grid-changed', refresh)
    timelineEvents.addEventListener('timeline-tracks-changed', refresh)
    return () => {
      timelineEvents.removeEventListener('timeline-grid-changed', refresh)
      timelineEvents.removeEventListener('timeline-tracks-changed', refresh)
    }
  }, [refresh])

  // A Trail clone draws under its source and has no layer of its own.
  const candidates = tracks.filter((t) => !isTrailClone(t))
  const placedCount = candidates.filter((t) => getTrackPlacement(t.id, layout).kind === 'layer').length
  const count = arrange.addUnplaced ? candidates.length : placedCount
  const cells = arrange.columns * arrange.rows

  const runArrange = async () => {
    if (busy || count === 0) return
    setBusy(true)
    try {
      await autoArrange(candidates, layout, {
        columns: arrange.columns, rows: arrange.rows, gap: arrange.gap / 100,
        addUnplaced: arrange.addUnplaced,
        keyAtTick: arrange.keyAtPlayhead ? Math.round(playheadTick()) : null,
      })
    } finally {
      setBusy(false)
    }
  }

  const canvasW = layout.canvasWidth ?? 1920
  const canvasH = layout.canvasHeight ?? 1080
  const previewFps = Number(layout.previewFps ?? 30)

  return (
    <aside className={styles.rail} role="group" aria-label="Layer tools" data-testid="layer-tools-rail">
      <section className={styles.section} aria-label="Auto-arrange">
        <SectionHeader>Auto-arrange</SectionHeader>
        <div className={styles.body}>
          <div className={styles.pair}>
            <NumberBox
              label="Collage columns" caption="Cols" className={styles.nb}
              value={arrange.columns} min={1} max={8} step={1} defaultValue={3}
              format={intFormat} parse={parseInt10}
              onCommit={(v) => setArrange({ columns: Math.round(v) })}
              hint="Columns of the collage"
            />
            <NumberBox
              label="Collage rows" caption="Rows" className={styles.nb}
              value={arrange.rows} min={1} max={8} step={1} defaultValue={3}
              format={intFormat} parse={parseInt10}
              onCommit={(v) => setArrange({ rows: Math.round(v) })}
              hint="Rows of the collage"
            />
          </div>
          <div className={styles.pair}>
            <NumberBox
              label="Collage gap" caption="Gap" className={styles.nb}
              value={arrange.gap} min={0} max={GAP_MAX} step={1} defaultValue={0} unit="%"
              onCommit={(v) => setArrange({ gap: Math.round(v) })}
              hint="Space left around each layer, as a share of its collage cell"
            />
            <Button
              size="sm"
              onClick={() => setArrange(fitGrid(count))}
              disabled={count === 0}
              hint="Set columns and rows to the smallest collage that holds every layer"
            >
              Fit
            </Button>
          </div>
          <Checkbox
            checked={arrange.addUnplaced}
            onChange={(next) => setArrange({ addUnplaced: next })}
            hint="Also add the tracks that are not in the video yet"
          >
            Add unplaced tracks
          </Checkbox>
          <Checkbox
            checked={arrange.keyAtPlayhead}
            onChange={(next) => setArrange({ keyAtPlayhead: next })}
            hint="Write Hold keys at the playhead instead of moving the layers for the whole song: the picture switches to this collage at that moment"
          >
            Key at playhead
          </Checkbox>
          <Button
            size="sm"
            className={styles.wide}
            glyph={<IcGridNine aria-hidden="true" />}
            onClick={runArrange}
            disabled={busy || count === 0}
            hint={arrange.keyAtPlayhead
              ? 'Switch to this collage at the playhead, with Hold keys on each layer’s Track Motion'
              : 'Lay the layers out as this collage, in track order, row by row. One undo step.'}
          >
            {`Arrange ${count} layer${count === 1 ? '' : 's'}`}
          </Button>
          {count > cells ? (
            <p className={styles.note} role="status">
              {`${count - cells} more than the collage holds: they share the first cells`}
            </p>
          ) : null}
        </div>
      </section>

      <section className={styles.section} aria-label="Snapping">
        <SectionHeader>Snap</SectionHeader>
        <div className={styles.body}>
          <Toggle
            size="sm" on={snapEnabled} onChange={setSnapEnabled}
            glyph={<IcMagnet aria-hidden="true" />}
            hint={snapEnabled
              ? 'Snapping on: a dragged layer catches the canvas, the snap grid and the other layers. Hold Alt to place it freely.'
              : 'Snapping off: layers go exactly where you drag them'}
          >
            Snap
          </Toggle>
          <div className={styles.pair}>
            <NumberBox
              label="Snap grid spacing" caption="Grid" className={styles.nb}
              value={gridSpacing} min={0} max={50} step={1} defaultValue={5} unit="%"
              onCommit={(v) => setGridSpacing(v)}
              disabled={!snapEnabled}
              hint="Distance between snap grid lines, in percent of the canvas. 0 turns the grid off."
            />
            <NumberBox
              label="Snap rotation step" caption="Rot" className={styles.nb}
              value={rotationStep} min={0} max={90} step={1} defaultValue={5}
              format={(x) => `${Math.round(x)}°`} parse={parseInt10}
              onCommit={(v) => setRotationStep(v)}
              disabled={!snapEnabled}
              hint="Rotation snaps to multiples of this angle. 0 turns it off."
            />
          </div>
        </div>
      </section>

      <MasterFxSection />

      <section className={styles.section} aria-label="Output">
        <SectionHeader>Output</SectionHeader>
        <div className={styles.body}>
          <Button
            ref={canvasTriggerRef}
            size="sm"
            className={styles.wide}
            onClick={(e) => {
              const r = e.currentTarget.getBoundingClientRect()
              setPopoverAnchor((a) => (a ? null : { right: r.right, bottom: r.bottom }))
            }}
            aria-expanded={popoverAnchor != null}
            hint="Project canvas: aspect, size and frame rate"
          >
            <span className={styles.numbers}>{canvasW}×{canvasH} · {previewFps}{THIN_SPACE}fps</span>
          </Button>
          {popoverAnchor && createPortal(
            <div
              className="tl-display-root"
              style={{ position: 'fixed', left: popoverAnchor.right, top: popoverAnchor.bottom, width: 0, height: 0, zIndex: 210 }}
            >
              <VideoCanvasSettingsPopover
                layout={layout}
                setLayout={setLayout}
                onClose={() => setPopoverAnchor(null)}
                triggerRef={canvasTriggerRef}
              />
            </div>,
            document.body,
          )}
        </div>
      </section>
    </aside>
  )
}
