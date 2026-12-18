// PanCrop presets: ready-made framings to grab in one click. Pure data.
//
// Each preset is a whole look (every PanCrop field), so applying one always
// gives the same picture whatever the clip had before. Keys are left alone: a
// keyed channel keeps following its keys.

const BASE = { fit: 'Cover', centerX: 0.5, centerY: 0.5, zoom: 1, rotationDeg: 0, flip: 'FollowTrack' }
const look = (patch) => Object.freeze({ ...BASE, ...patch })

export const PANCROP_PRESETS = Object.freeze([
  { id: 'default', label: 'Default', hint: 'Fill the layer, centred, no zoom. Where a new clip starts.', lens: look({}) },
  { id: 'whole', label: 'Whole picture', hint: 'Fit all of the source inside the layer; the rest stays empty.', lens: look({ fit: 'Contain' }) },
  { id: 'stretch', label: 'Stretch', hint: 'Stretch the source to the layer, ignoring its shape.', lens: look({ fit: 'Stretch' }) },
  { id: 'closeup', label: 'Close-up', hint: 'Zoom in 1.5x on the middle.', lens: look({ zoom: 1.5 }) },
  { id: 'extreme', label: 'Extreme close-up', hint: 'Zoom in 2.5x on the middle.', lens: look({ zoom: 2.5 }) },
  { id: 'face', label: 'Face', hint: 'Zoom in 1.8x a little above the middle, where a character\'s face usually is.', lens: look({ zoom: 1.8, centerY: 0.38 }) },
  { id: 'left', label: 'Left half', hint: 'Zoom in 2x on the left half of the source.', lens: look({ zoom: 2, centerX: 0.25 }) },
  { id: 'right', label: 'Right half', hint: 'Zoom in 2x on the right half of the source.', lens: look({ zoom: 2, centerX: 0.75 }) },
  { id: 'mirror', label: 'Mirrored', hint: 'Mirror left to right, whatever the track\'s flip cycle says.', lens: look({ flip: 'Horizontal' }) },
  { id: 'upsideDown', label: 'Upside down', hint: 'Turn the picture 180 degrees.', lens: look({ rotationDeg: 180 }) },
  // 1.3x keeps a 16:9 picture covering its layer at 10 degrees (cos 10 + 16/9 sin 10 = 1.29).
  { id: 'tilt', label: 'Tilted', hint: 'Turn 10 degrees and zoom in 1.3x so the corners stay filled.', lens: look({ rotationDeg: -10, zoom: 1.3 }) },
].map(Object.freeze))

export const panCropPreset = (id) => PANCROP_PRESETS.find((p) => p.id === id) ?? null

/** Options for a Select: value = preset id. */
export const PANCROP_PRESET_OPTIONS = PANCROP_PRESETS.map((p) => ({ value: p.id, label: p.label, hint: p.hint }))
