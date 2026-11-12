import { create } from 'zustand'

// "Manage plugins…" from anywhere (the PluginBrowser footer, its empty states)
// opens Settings > Application > Plugins, optionally at one section of the
// PluginManager ('problems', 'folders', ...). XlethRoot owns whether Settings is
// shown; SettingsPanel switches to the Plugins page; PluginManager scrolls to the
// section. A nonce makes a repeat request for the same section count.

export const usePluginManagerNav = create((set) => ({
  request: null, // { section: string | null, nonce: number }
  open: (section = null) => set((s) => ({ request: { section, nonce: (s.request?.nonce ?? 0) + 1 } })),
}))

export function openPluginManager(section = null) {
  console.info(`[PluginUI] open plugin manager${section ? ` at ${section}` : ''}`)
  usePluginManagerNav.getState().open(section)
}
