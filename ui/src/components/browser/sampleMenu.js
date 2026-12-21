import { labelColor } from '../../constants/labels.js'
import { iconComponent } from '../../ui-kit/icons'
import { DrawToolIcon, SamplerIcon, SandboxIcon, SplitSyllablesIcon } from '../../ui-kit'
import { createElement } from 'react'
import styles from './Browser.module.css'

const IcArrowCounterClockwise = iconComponent('arrow-counter-clockwise')
const IcArrowSquareOut = iconComponent('arrow-square-out')
const IcExport = iconComponent('export')
const IcFolder = iconComponent('folder-simple')
const IcPalette = iconComponent('palette')
const IcPencilSimpleLine = iconComponent('pencil-simple-line')
const IcSwapAudio = iconComponent('waveform')
const IcSwapVideo = iconComponent('film-strip')
const IcTrash = iconComponent('trash')

/**
 * The sample's right-click menu, as ContextMenu items. Order: edit the sample,
 * then name and category, then its audio, then its picture, then Delete. The
 * categories are one submenu: as eight separate rows they pushed the audio and
 * video actions off the bottom of a 1080p window.
 *
 * `actions` holds the handlers; a section whose handler does not apply (a Quote's
 * syllables, a replaced file's Revert, a picture) is left out.
 */
export function buildSampleMenu({ region, hasVideo, labels, actions }) {
  const swatch = (label) => createElement('span', { className: styles.swatch, style: { background: labelColor(label) } })
  return [
    ...(region.label === 'Pitch' ? [{ label: 'Sampler Settings', icon: SamplerIcon, onClick: actions.openSampler }] : []),
    { label: 'Edit in Sample Picker', icon: DrawToolIcon, onClick: actions.openPicker },
    { label: 'Edit in External Editor', icon: IcArrowSquareOut, onClick: actions.editExternally },
    ...(region.label === 'Quote' ? [{ label: 'Split Syllables', icon: SplitSyllablesIcon, onClick: actions.splitSyllables }] : []),
    { label: 'Open in Sample Sandbox', icon: SandboxIcon, onClick: actions.openSandbox },
    { type: 'separator' },
    { label: 'Rename', icon: IcPencilSimpleLine, onClick: actions.rename },
    {
      label: 'Move to',
      icon: IcFolder,
      items: labels.map((label) => ({
        label, icon: swatch(label), checked: label === region.label ? true : undefined,
        disabled: label === region.label, onClick: () => actions.moveTo(label),
      })),
    },
    { type: 'separator' },
    { label: 'Swap Audio…', icon: IcSwapAudio, onClick: actions.swapAudio },
    ...(region.hasSwappedAudio ? [{ label: 'Revert Audio', icon: IcArrowCounterClockwise, onClick: actions.revertAudio }] : []),
    { label: 'Export Audio', icon: IcExport, onClick: actions.exportAudio },
    ...(hasVideo ? [
      { type: 'separator' },
      { label: 'Color Grade…', icon: IcPalette, onClick: actions.colorGrade },
      { label: 'Swap Video…', icon: IcSwapVideo, onClick: actions.swapVideo },
      ...(region.hasSwappedVideo ? [{ label: 'Revert Video', icon: IcArrowCounterClockwise, onClick: actions.revertVideo }] : []),
      { label: 'Export Video', icon: IcExport, onClick: actions.exportVideo },
    ] : []),
    { type: 'separator' },
    { label: 'Delete', icon: IcTrash, danger: true, onClick: actions.remove },
  ]
}
