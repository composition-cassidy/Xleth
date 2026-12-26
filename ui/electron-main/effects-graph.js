'use strict';

// ── Graph-mode routing + graph-owned effect instances (FXG.3-b) ───────────────
// All 10 handlers (graph-owned effect instances FXG.3-b / parameter
// descriptors FXG.4-a, and the hydrate/sync/adopt topology ops FXG.3-d) are
// now registered by rpc-registry.js from ui/rpc-manifest.js (AUDIT.md S1
// slice 7) as plain safeHandler pass-throughs (graphState persistence keeps the renderer in sync,
// so no chain re-fetch is wanted — see the FXG.3-b design). This module has no
// handlers left; it is kept as an empty init stub so main.js's wiring is
// unchanged. See docs/rpc-manifest.md.

function init(_deps) {
  // intentionally empty — see header.
}

module.exports = { init };
