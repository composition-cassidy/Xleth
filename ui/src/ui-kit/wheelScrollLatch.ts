// A scroll that passes over a knob stays a scroll. Value controls step on the wheel, so
// scrolling a panel used to change whatever control slid under the pointer, often without an
// undo entry (mixer and audio effect values). While a scroll is running, controls leave the
// wheel alone; rest the pointer on one and the next notch is its own again.

const HOLD_MS = 350;
let lastScrollAt = -Infinity;

/** A wheel event just scrolled something. */
export function noteWheelScroll(): void {
  lastScrollAt = performance.now();
}

/** True while a wheel scroll that began elsewhere is still running. */
export function isWheelScrolling(): boolean {
  return performance.now() - lastScrollAt < HOLD_MS;
}

/** Tests only: forget the last scroll. */
export function resetWheelScroll(): void {
  lastScrollAt = -Infinity;
}

// Bubble phase, at the window: whatever used the wheel for itself (a value step, a canvas
// zoom) has called preventDefault by now, so what is left is scrolling.
if (typeof window !== 'undefined' && typeof window.addEventListener === 'function') {
  window.addEventListener('wheel', (e) => {
    if (!e.defaultPrevented && !e.ctrlKey) noteWheelScroll();
  }, { passive: true });
}
