import { create } from 'zustand'

// The viewer's layer tools. The magnet (snapEnabled) snaps a Track Motion drag
// to the canvas, the snap grid and the other layers; its settings sit beside
// it, like the Snap Settings of a video editor's track motion window. The
// Auto-arrange settings are remembered between uses.
const useLayerToolStore = create((set) => ({
  // The layer rails beside the picture (the header's Layers toggle).
  railsOpen: false,
  setRailsOpen: (value) => set({ railsOpen: !!value }),

  // What a drag on the picture edits: 'motion' places the layer (Track
  // Motion), 'pancrop' frames the source inside it (PanCrop).
  tool: 'motion',
  setTool: (value) => set({ tool: value === 'pancrop' ? 'pancrop' : 'motion' }),

  snapEnabled: true,
  setSnapEnabled: (value) => set({ snapEnabled: !!value }),
  gridSpacing: 5,        // percent of the canvas between snap grid lines; 0 = no grid
  setGridSpacing: (value) => set({ gridSpacing: Math.min(50, Math.max(0, Number(value) || 0)) }),
  rotationStep: 5,       // degrees; 0 = free rotation
  setRotationStep: (value) => set({ rotationStep: Math.min(90, Math.max(0, Number(value) || 0)) }),

  arrange: { columns: 3, rows: 3, gap: 0, addUnplaced: true, keyAtPlayhead: false },
  setArrange: (patch) => set((s) => ({ arrange: { ...s.arrange, ...patch } })),
}))

export default useLayerToolStore
