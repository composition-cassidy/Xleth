#pragma once

// cell_layers.h: places a track in a cell of a `columns` x `rows` arrangement, as
// the boxed layer with that cell's rect. Positions and spans are in fine units
// (kGridSubUnitsPerColumn per column).

#include "model/LegacyGrid.h"

using xleth::legacy::kGridSubUnitsPerColumn;
using xleth::legacy::kGridSubUnitsPerRow;

inline FullscreenLayer cellLayer(const GridLayout& g, int trackId, int x, int y,
                                 int spanX, int spanY, float opacity, int zOrder) {
    FullscreenLayer l;
    l.trackId = trackId;
    l.opacity = opacity;
    l.zOrder  = zOrder;
    l.hasBox  = true;
    xleth::legacy::slotCanvasRect(x, y, spanX, spanY, g.columns, g.rows, g.gapScale,
                                  l.boxX, l.boxY, l.boxW, l.boxH);
    return l;
}

// The same for a request handed straight to the compositor.
template <class Request>
inline void placeInCell(Request& r, int x, int y, int spanX, int spanY, int columns, int rows) {
    r.hasBox = true;
    xleth::legacy::slotCanvasRect(x, y, spanX, spanY, columns, rows, 0.0f,
                                  r.box[0], r.box[1], r.box[2], r.box[3]);
}

// Track Motion offsets are canvas fractions. Turns offsets written in cells of a
// `columns` x `rows` arrangement into them.
inline void offsetsFromCells(TrackInfo& t, int columns, int rows) {
    t.roam.base.offsetX /= columns;
    t.roam.base.offsetY /= rows;
    for (RoamKey& k : t.roam.keys) {
        if (k.channel == RoamChannel::OffsetX) k.value /= columns;
        if (k.channel == RoamChannel::OffsetY) k.value /= rows;
    }
}
