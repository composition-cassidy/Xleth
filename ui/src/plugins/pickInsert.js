// What an insert path is given for a PluginBrowser pick (P5).
//   stock family       → its stock id ('compressor')
//   third-party family → the chosen variant's legacy id (createIdentifierString)
// The legacy id is what every chain node, the FX Chain Library and the vendor
// tag lookups already carry; the engine also accepts a stableId (P4), but a
// legacy id keeps the node's pluginId identical to a pre-P5 insert.

export function pluginIdForPick(family, variant = null) {
  if (!family) return null
  if (family.isStock) return family.stockId ?? family.pluginId ?? null
  const v = variant ?? family.active
  return v?.legacyId ?? family.pluginId ?? null
}

export function displayNameForPick(family) {
  return family?.displayName ?? null
}
