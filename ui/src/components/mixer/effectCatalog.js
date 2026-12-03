// The stock-effect catalog: which effects XLETH ships and the category each
// sits in. Third-party plugins and the add-effect UI are elsewhere: the
// PluginBrowser popover (components/plugins/) reads stock and third-party
// families from pluginLibraryStore, which builds the stock ones from
// EFFECT_CATEGORIES below (P5; the add-menu builders that used to live here
// are gone).
//
// This module only describes WHAT ships (pluginId + label + category). It is
// storage- and routing-agnostic.

import { categoryLabel } from '../../plugins/pluginTaxonomy.js'

// Category ids and labels come from the shared taxonomy (P4,
// plugins/pluginTaxonomy.js) so stock and third-party effects use one set of
// categories. Membership is fixed here; the order follows CATEGORIES. Only
// categories with stock members are listed. The old "Time" category is split
// by function: Delay (a delay line) and Reverb (a reverberator).
const STOCK_MEMBERSHIP = [
  ['dynamics', [
    { label: 'Compressor', id: 'compressor' },
    { label: 'Glue Comp', id: 'glue' },
    { label: 'Opto Comp', id: 'opto' },
    { label: 'FET Comp', id: 'fet' },
    { label: 'Vari-Mu Comp', id: 'varimu' },
    { label: 'Limiter', id: 'limiter' },
    { label: 'APEX', id: 'apex' },
    { label: 'GLOSS', id: 'gloss' },
    { label: 'Overdone', id: 'overdone' },
    { label: 'Transient Proc', id: 'transientproc' },
    { label: 'Resonance Suppressor', id: 'resonancesuppressor' },
  ]],
  ['eq-filter', [
    { label: 'Xleth EQ', id: 'xletheq' },
    { label: 'Xleth Filter', id: 'xlethfilter' },
  ]],
  ['distortion', [
    { label: 'Distortion', id: 'distortion' },
    { label: 'Waveshaper', id: 'waveshaper' },
    { label: 'Amp Stack', id: 'amp' },
  ]],
  ['modulation', [
    { label: 'UniFlange', id: 'uniflange' },
    { label: 'Chorus', id: 'chorus' },
    { label: 'Flanger', id: 'flanger' },
    { label: 'Phaser', id: 'phaser' },
    { label: 'Phanjer', id: 'phanjer' },
  ]],
  ['delay', [
    { label: 'Delay', id: 'delay' },
  ]],
  ['reverb', [
    { label: 'Reverb', id: 'reverb' },
  ]],
  ['pitch', [
    { label: 'Pitch Shifter', id: 'pitchshifter' },
    { label: 'Szkrezh', id: 'szkrezh' },
  ]],
  ['utility', [
    { label: 'Smart Balance', id: 'smartbalance' },
    { label: 'Fedda', id: 'fedda' },
  ]],
]

export const EFFECT_CATEGORIES = STOCK_MEMBERSHIP.map(([id, submenu]) => ({
  id,
  label: categoryLabel(id),
  submenu,
}))

// Every stock pluginId, derived from EFFECT_CATEGORIES so there is exactly one
// list to keep current. Used to decide whether an effect is ours or a scanned
// third-party plugin.
export const STOCK_EFFECT_IDS = new Set(
  EFFECT_CATEGORIES.flatMap((category) => category.submenu.map((effect) => effect.id)),
)

// The author tag an effect module shows: stock effects are all authored here,
// a scanned plugin shows its own vendor. Returns null when neither applies (an
// unknown/placeholder id, or a plugin scanned without a vendor string) so the
// caller can render nothing rather than a misleading attribution.
export const STOCK_EFFECT_VENDOR = 'XLETH'

export function resolveEffectVendorTag(pluginId, vstPlugins = []) {
  if (typeof pluginId !== 'string' || pluginId.length === 0) return null
  if (STOCK_EFFECT_IDS.has(pluginId)) return STOCK_EFFECT_VENDOR
  const vendor = vstPlugins.find((plugin) => plugin?.id === pluginId)?.vendor
  return typeof vendor === 'string' && vendor.trim().length > 0 ? vendor.trim() : null
}
