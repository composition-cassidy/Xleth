// Where a floating surface (menu, popover, picker) goes. One rule for all of them: open at the
// point asked for; when it does not fit, flip to the other side of that point; when it fits on
// neither side, pin it to the edge; never taller or wider than what the user can see.

/** A rectangle in client px (the coordinates of clientX / clientY and getBoundingClientRect). */
export interface Viewport {
  left: number;
  top: number;
  right: number;
  bottom: number;
}

/** Gap kept between a floating surface and the edge of the visible window. */
export const VIEWPORT_MARGIN = 4;

// A maximised window overhangs its display by its invisible resize frame (8 px on Windows).
const FRAME_OVERHANG = 16;

interface WindowLike {
  innerWidth: number;
  innerHeight: number;
  outerWidth?: number;
  outerHeight?: number;
  screenX?: number;
  screenY?: number;
  screen?: { availLeft?: number; availTop?: number; availWidth?: number; availHeight?: number };
}

/**
 * The part of the window the user can actually see, in client px: the client area minus whatever
 * hangs outside the display's work area (a window sized or dragged under the taskbar reports the
 * hidden strip as part of innerHeight). Screen and outer sizes are device-independent px while
 * client px shrink with the UI scale (Electron zoom), so the overhang is converted. A side is only
 * trimmed while more than half the window stays visible on that axis: a window parked mostly
 * off-screen keeps its full client area.
 */
export function visibleViewport(win: WindowLike = window): Viewport {
  const full: Viewport = { left: 0, top: 0, right: win.innerWidth, bottom: win.innerHeight };
  const s = win.screen;
  const ok = (n: unknown): n is number => typeof n === 'number' && Number.isFinite(n);
  if (!s || !ok(s.availWidth) || !ok(s.availHeight) || s.availWidth <= 0 || s.availHeight <= 0) return full;
  if (!ok(win.outerWidth) || !ok(win.outerHeight) || win.outerWidth <= 0 || win.outerHeight <= 0) return full;
  if (!ok(win.screenX) || !ok(win.screenY) || win.innerWidth <= 0 || win.innerHeight <= 0) return full;
  const availLeft = ok(s.availLeft) ? s.availLeft : 0;
  const availTop = ok(s.availTop) ? s.availTop : 0;
  // Client px per device-independent px (the window is frameless: outer is the client area).
  const kx = win.innerWidth / win.outerWidth;
  const ky = win.innerHeight / win.outerHeight;
  const cut = (overhang: number, k: number, size: number) => {
    if (overhang <= FRAME_OVERHANG) return 0;
    const px = overhang * k;
    return px < size / 2 ? px : 0;
  };
  const l = cut(availLeft - win.screenX, kx, win.innerWidth);
  const t = cut(availTop - win.screenY, ky, win.innerHeight);
  const r = cut(win.screenX + win.outerWidth - (availLeft + s.availWidth), kx, win.innerWidth);
  const b = cut(win.screenY + win.outerHeight - (availTop + s.availHeight), ky, win.innerHeight);
  if (l + r >= win.innerWidth / 2 || t + b >= win.innerHeight / 2) return full;
  return { left: l, top: t, right: win.innerWidth - r, bottom: win.innerHeight - b };
}

export interface PlaceRequest {
  /** Wanted top-left corner. */
  x: number;
  y: number;
  /** The surface's own layout size. */
  width: number;
  height: number;
  /** With no room to the right of `x`: put the RIGHT edge here instead. Undefined: slide left to fit. */
  flipX?: number;
  /**
   * With no room below `y`: put the BOTTOM edge here instead (default `y`, the pointer).
   * `Infinity` never flips: the surface slides up just far enough to fit (one that grows while open).
   */
  flipY?: number;
  /** Default: the visible window. */
  viewport?: Viewport;
  margin?: number;
}

export interface Placement {
  left: number;
  top: number;
  /** Room for the surface between the margins: give it this as `max-height` and let it scroll. */
  maxHeight: number;
  maxWidth: number;
  flippedX: boolean;
  flippedY: boolean;
}

/** Pure: where a `width` x `height` surface asked for at (x, y) goes inside `viewport`. */
export function placeInViewport(req: PlaceRequest): Placement {
  const vp = req.viewport ?? visibleViewport();
  const m = req.margin ?? VIEWPORT_MARGIN;
  const minLeft = vp.left + m;
  const minTop = vp.top + m;
  const maxWidth = Math.max(0, vp.right - vp.left - m * 2);
  const maxHeight = Math.max(0, vp.bottom - vp.top - m * 2);
  const w = Math.min(req.width, maxWidth);
  const h = Math.min(req.height, maxHeight);
  const maxLeft = vp.right - m - w;
  const maxTop = vp.bottom - m - h;

  let left = req.x;
  let flippedX = false;
  if (left > maxLeft) {
    if (req.flipX !== undefined && req.flipX - w >= minLeft) { left = Math.min(req.flipX - w, maxLeft); flippedX = true; }
    else left = maxLeft;
  }
  left = Math.max(minLeft, left);

  let top = req.y;
  let flippedY = false;
  if (top > maxTop) {
    const bottom = req.flipY ?? req.y;
    if (bottom - h >= minTop) { top = Math.min(bottom - h, maxTop); flippedY = true; }
    else top = maxTop;
  }
  top = Math.max(minTop, top);

  return { left, top, maxHeight, maxWidth, flippedX, flippedY };
}
