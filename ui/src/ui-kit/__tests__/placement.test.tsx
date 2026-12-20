/**
 * @vitest-environment jsdom
 */
import React, { act } from 'react';
import { createRoot, type Root } from 'react-dom/client';
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import { Menu, MenuItem, MenuSeparator, placeInViewport, visibleViewport } from '../index';

(globalThis as { IS_REACT_ACT_ENVIRONMENT?: boolean }).IS_REACT_ACT_ENVIRONMENT = true;

const VP = { left: 0, top: 0, right: 1920, bottom: 1080 };

describe('placeInViewport', () => {
  it('leaves a surface that fits where it was asked for', () => {
    const p = placeInViewport({ x: 100, y: 200, width: 200, height: 300, viewport: VP });
    expect(p).toMatchObject({ left: 100, top: 200, flippedX: false, flippedY: false, maxHeight: 1072, maxWidth: 1912 });
  });

  it('opens upward from the point when there is no room below (the recorded sample menu)', () => {
    // Right-click on a row at y=852 of a 1080px window, menu 510px tall.
    const p = placeInViewport({ x: 90, y: 852, width: 200, height: 510, viewport: VP });
    expect(p.flippedY).toBe(true);
    expect(p.top).toBe(852 - 510);
    expect(p.top + 510).toBeLessThanOrEqual(852);
  });

  it('flips to an explicit flipY (a submenu ends at its row bottom)', () => {
    const p = placeInViewport({ x: 10, y: 1000, flipY: 1024, width: 100, height: 200, viewport: VP });
    expect(p.top).toBe(824);
  });

  it('pins to the bottom margin when it fits on neither side of the point', () => {
    const p = placeInViewport({ x: 10, y: 500, width: 100, height: 700, viewport: VP });
    expect(p.flippedY).toBe(false);
    expect(p.top).toBe(1080 - 4 - 700);
  });

  it('caps a surface taller than the window: top margin, maxHeight is the room there is', () => {
    const p = placeInViewport({ x: 10, y: 500, width: 100, height: 5000, viewport: { left: 0, top: 0, right: 800, bottom: 600 } });
    expect(p.top).toBe(4);
    expect(p.maxHeight).toBe(592);
  });

  it('slides left at the right edge, or flips when a flip point is given', () => {
    expect(placeInViewport({ x: 1900, y: 10, width: 200, height: 50, viewport: VP }).left).toBe(1920 - 4 - 200);
    const flipped = placeInViewport({ x: 1900, y: 10, flipX: 1700, width: 200, height: 50, viewport: VP });
    expect(flipped).toMatchObject({ left: 1500, flippedX: true });
    // No room on the flip side either: slide.
    expect(placeInViewport({ x: 300, y: 10, flipX: 100, width: 200, height: 50, viewport: { left: 0, top: 0, right: 400, bottom: 300 } }).left).toBe(196);
  });

  it('never leaves the top-left margin, in a viewport that does not start at 0', () => {
    const p = placeInViewport({ x: -50, y: -50, width: 100, height: 100, viewport: { left: 20, top: 30, right: 500, bottom: 500 } });
    expect(p).toMatchObject({ left: 24, top: 34 });
  });

  it('every corner of the window keeps the whole surface inside', () => {
    for (const [x, y] of [[0, 0], [1919, 0], [0, 1079], [1919, 1079]]) {
      for (const flipX of [undefined, x]) {
        const p = placeInViewport({ x, y, flipX, width: 220, height: 340, viewport: VP });
        expect(p.left).toBeGreaterThanOrEqual(4);
        expect(p.top).toBeGreaterThanOrEqual(4);
        expect(p.left + 220).toBeLessThanOrEqual(1916);
        expect(p.top + 340).toBeLessThanOrEqual(1076);
      }
    }
  });
});

describe('visibleViewport', () => {
  const screen = { availLeft: 0, availTop: 0, availWidth: 1920, availHeight: 1032 };

  it('is the client area for a window inside the work area', () => {
    expect(visibleViewport({ innerWidth: 1200, innerHeight: 800, outerWidth: 1200, outerHeight: 800, screenX: 100, screenY: 100, screen }))
      .toEqual({ left: 0, top: 0, right: 1200, bottom: 800 });
  });

  it('drops the strip of a window that hangs under the taskbar', () => {
    // A 1920x1080 window at 0,0 on a 1080p display whose taskbar takes the bottom 48px.
    expect(visibleViewport({ innerWidth: 1920, innerHeight: 1080, outerWidth: 1920, outerHeight: 1080, screenX: 0, screenY: 0, screen }))
      .toEqual({ left: 0, top: 0, right: 1920, bottom: 1032 });
  });

  it('converts the overhang to client px under UI scale (Electron zoom 150 %)', () => {
    const v = visibleViewport({ innerWidth: 1280, innerHeight: 720, outerWidth: 1920, outerHeight: 1080, screenX: 0, screenY: 0, screen });
    expect(v.bottom).toBeCloseTo(720 - 48 / 1.5);
    expect(v.right).toBe(1280);
  });

  it('ignores the resize frame of a maximised window and a window mostly off-screen', () => {
    expect(visibleViewport({ innerWidth: 1920, innerHeight: 1032, outerWidth: 1936, outerHeight: 1048, screenX: -8, screenY: -8, screen }))
      .toEqual({ left: 0, top: 0, right: 1920, bottom: 1032 });
    expect(visibleViewport({ innerWidth: 1200, innerHeight: 800, outerWidth: 1200, outerHeight: 800, screenX: 100, screenY: 900, screen }).bottom)
      .toBe(800);
  });

  it('falls back to the client area when the screen is unknown (jsdom, tests)', () => {
    expect(visibleViewport({ innerWidth: 640, innerHeight: 480 })).toEqual({ left: 0, top: 0, right: 640, bottom: 480 });
    expect(visibleViewport({ innerWidth: 640, innerHeight: 480, outerWidth: 0, outerHeight: 0, screenX: 0, screenY: 0, screen: { availWidth: 0, availHeight: 0 } }))
      .toEqual({ left: 0, top: 0, right: 640, bottom: 480 });
  });
});

describe('Menu placement and submenu', () => {
  let container: HTMLDivElement;
  let root: Root;
  const W = 1000;
  const H = 800;
  const MENU_W = 200;
  const MENU_H = 300;

  beforeEach(() => {
    container = document.createElement('div');
    document.body.appendChild(container);
    root = createRoot(container);
    Object.defineProperty(window, 'innerWidth', { value: W, configurable: true });
    Object.defineProperty(window, 'innerHeight', { value: H, configurable: true });
    // jsdom has no layout: a menu, and every row in it, measures as a 200x300 box at the menu's inline left/top.
    vi.spyOn(HTMLElement.prototype, 'getBoundingClientRect').mockImplementation(function rect(this: HTMLElement) {
      const host = this.closest<HTMLElement>('[role="menu"]') ?? this;
      const left = parseFloat(host.style.left) || 0;
      const top = parseFloat(host.style.top) || 0;
      return { left, top, right: left + MENU_W, bottom: top + MENU_H, width: MENU_W, height: MENU_H, x: left, y: top, toJSON() {} } as DOMRect;
    });
  });

  afterEach(() => {
    act(() => root.unmount());
    container.remove();
    document.body.innerHTML = '';
    vi.restoreAllMocks();
  });

  const menus = () => Array.from(document.querySelectorAll<HTMLElement>('[role="menu"]'));
  const box = (el: HTMLElement) => ({ left: parseFloat(el.style.left), top: parseFloat(el.style.top) });
  const key = (el: Element | Window, k: string) =>
    act(() => { el.dispatchEvent(new KeyboardEvent('keydown', { key: k, bubbles: true, cancelable: true })); });

  it('a context menu opened in the bottom-right corner stays inside the window', () => {
    act(() => root.render(
      <Menu x={W - 2} y={H - 2} kind="context" onClose={() => {}}><MenuItem>a</MenuItem></Menu>,
    ));
    const { left, top } = box(menus()[0]);
    expect(left).toBeGreaterThanOrEqual(4);
    expect(top).toBeGreaterThanOrEqual(4);
    // Up and to the left of the pointer, inside the margin, and never taller than the window.
    expect(left).toBe(W - 4 - MENU_W);
    expect(top).toBe(H - 4 - MENU_H);
    expect(parseFloat(menus()[0].style.maxHeight)).toBe(H - 8);
  });

  it('follows the window when it shrinks', () => {
    act(() => root.render(<Menu x={700} y={450} onClose={() => {}}><MenuItem>a</MenuItem></Menu>));
    expect(box(menus()[0])).toEqual({ left: 700, top: 450 });
    Object.defineProperty(window, 'innerWidth', { value: 600, configurable: true });
    Object.defineProperty(window, 'innerHeight', { value: 500, configurable: true });
    act(() => { window.dispatchEvent(new Event('resize')); });
    const { left, top } = box(menus()[0]);
    expect(left + MENU_W).toBeLessThanOrEqual(596);
    expect(top + MENU_H).toBeLessThanOrEqual(496);
  });

  const withSub = (onClose: () => void, run: () => void) => (
    <Menu x={W - 210} y={H - 310} onClose={onClose}>
      <MenuItem>Rename</MenuItem>
      <MenuItem submenu={<><MenuItem onSelect={run}>Kick</MenuItem><MenuItem>Snare</MenuItem></>}>Move to</MenuItem>
      <MenuSeparator />
      <MenuItem>Delete</MenuItem>
    </Menu>
  );
  const row = (text: string) =>
    Array.from(document.querySelectorAll<HTMLElement>('[role="menuitem"]')).find((b) => b.textContent === text)!;

  it('a submenu row opens with ArrowRight, focuses its first item, and closes with ArrowLeft or Escape alone', () => {
    const onClose = vi.fn();
    act(() => root.render(withSub(onClose, () => {})));
    const moveTo = row('Move to');
    expect(moveTo.getAttribute('aria-haspopup')).toBe('menu');
    expect(moveTo.getAttribute('aria-expanded')).toBe('false');
    act(() => moveTo.focus());
    key(moveTo, 'ArrowRight');
    expect(menus()).toHaveLength(2);
    expect(moveTo.getAttribute('aria-expanded')).toBe('true');
    expect(document.activeElement?.textContent).toBe('Kick');

    // Arrow keys stay in the submenu (the parent does not steal them through the React tree).
    key(document.activeElement!, 'ArrowDown');
    expect(document.activeElement?.textContent).toBe('Snare');

    key(document.activeElement!, 'ArrowLeft');
    expect(menus()).toHaveLength(1);
    expect(document.activeElement).toBe(moveTo);
    expect(onClose).not.toHaveBeenCalled();

    key(moveTo, 'ArrowRight');
    expect(menus()).toHaveLength(2);
    key(window, 'Escape');
    expect(menus()).toHaveLength(1);
    expect(onClose).not.toHaveBeenCalled();
    key(window, 'Escape');
    expect(onClose).toHaveBeenCalledTimes(1);
  });

  it('a submenu opens on hover, closes when another row is hovered, and a pick closes the whole menu', () => {
    const onClose = vi.fn();
    const run = vi.fn();
    act(() => root.render(withSub(onClose, run)));
    // React derives mouseenter from mouseover.
    const hover = (el: Element) => act(() => { el.dispatchEvent(new MouseEvent('mouseover', { bubbles: true })); });
    hover(row('Move to'));
    expect(menus()).toHaveLength(2);
    hover(row('Delete'));
    expect(menus()).toHaveLength(1);
    hover(row('Move to'));
    act(() => { row('Kick').dispatchEvent(new MouseEvent('mousedown', { bubbles: true })); });
    expect(onClose).not.toHaveBeenCalled();
    act(() => row('Kick').click());
    expect(run).toHaveBeenCalledTimes(1);
    expect(onClose).toHaveBeenCalledTimes(1);
  });

  it('a submenu with no room on the right opens to the left of its parent, inside the window', () => {
    act(() => root.render(withSub(() => {}, () => {})));
    const parent = box(menus()[0]);
    act(() => row('Move to').click());
    const sub = box(menus()[1]);
    expect(sub.left + MENU_W).toBeLessThanOrEqual(parent.left + 2);
    expect(sub.left).toBeGreaterThanOrEqual(4);
    expect(sub.top + MENU_H).toBeLessThanOrEqual(H - 4);
  });
});
