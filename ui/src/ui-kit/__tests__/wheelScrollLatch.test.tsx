// @vitest-environment jsdom
import React, { act } from 'react';
import { createRoot, type Root } from 'react-dom/client';
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import { linearScale } from '../valueScale';
import { useValueDrag } from '../useValueDrag';
import { resetWheelScroll } from '../wheelScrollLatch';

(globalThis as { IS_REACT_ACT_ENVIRONMENT?: boolean }).IS_REACT_ACT_ENVIRONMENT = true;

let container: HTMLDivElement;
let root: Root;
let now = 0;
const onCommit = vi.fn();

function Harness() {
  const drag = useValueDrag({ value: 50, scale: linearScale(0, 100), onCommit });
  return <div><div ref={drag.ref} role="slider" tabIndex={0} /><p>panel</p></div>;
}
const wheel = (el: Element) => {
  const ev = new WheelEvent('wheel', { deltaY: -120, bubbles: true, cancelable: true });
  act(() => { el.dispatchEvent(ev); });
  return ev;
};

beforeEach(() => {
  now = 10_000;
  vi.spyOn(performance, 'now').mockImplementation(() => now);
  resetWheelScroll();
  onCommit.mockClear();
  container = document.createElement('div');
  document.body.appendChild(container);
  root = createRoot(container);
  act(() => root.render(<Harness />));
});
afterEach(() => { act(() => root.unmount()); container.remove(); vi.restoreAllMocks(); });

const slider = () => container.querySelector('[role="slider"]')!;
const panel = () => container.querySelector('p')!;

describe('a scroll passing over a value control', () => {
  it('a wheel that starts on the control steps it', () => {
    expect(wheel(slider()).defaultPrevented).toBe(true);
    expect(onCommit).toHaveBeenCalledTimes(1);
  });

  it('a running scroll does not edit it, for as long as the scroll keeps going', () => {
    wheel(panel());
    for (let i = 0; i < 5; i++) {
      now += 100;
      expect(wheel(slider()).defaultPrevented).toBe(false);
    }
    expect(onCommit).not.toHaveBeenCalled();
  });

  it('after a pause the wheel is the control\'s again', () => {
    wheel(panel());
    now += 400;
    wheel(slider());
    expect(onCommit).toHaveBeenCalledTimes(1);
  });

  it('stepping the control does not count as a scroll', () => {
    wheel(slider());
    now += 50;
    wheel(slider());
    expect(onCommit).toHaveBeenCalledTimes(2);
  });
});
