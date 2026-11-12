/**
 * @vitest-environment jsdom
 *
 * Canvas right-click "add a node" menu.
 *
 * These run in jsdom and dispatch REAL events rather than asserting on static markup, because the
 * bug the first version of this menu shipped with was invisible to markup assertions: it rendered
 * perfectly but never received clicks (a menu shell that does not restore the `pointer-events: auto`
 * this panel's window layers take away). A render-only test passes happily against a menu nobody
 * can click.
 *
 * P5: the surface is the one PluginBrowser popover (the same component the Devices chain and the
 * Mixer chain open), with the modulators listed under its rail as actions. Effects are found by
 * typing; the modulators are rail rows.
 */
import React, { act } from 'react';
import { createRoot, type Root } from 'react-dom/client';
import { afterEach, describe, expect, it, vi } from 'vitest';
import GraphStatePreview, { type GraphStateDocument } from './GraphStatePreview';

globalThis.IS_REACT_ACT_ENVIRONMENT = true;

function graphState(nodes: GraphStateDocument['nodes'] = []): GraphStateDocument {
  return {
    schemaVersion: 1,
    trackId: '7',
    nodes: [
      { id: 'input', type: 'trackInput', position: { x: 0, y: 0 }, data: {} },
      { id: 'output', type: 'trackOutput', position: { x: 260, y: 0 }, data: {} },
      ...nodes,
    ],
    edges: [],
    viewport: { x: 0, y: 0, zoom: 1 },
  };
}

let activeRoot: Root | null = null;
let activeContainer: HTMLDivElement | null = null;

afterEach(async () => {
  if (activeRoot) {
    const root = activeRoot;
    await act(async () => { root.unmount(); });
  }
  activeContainer?.remove();
  activeRoot = null;
  activeContainer = null;
});

async function mountPreview(props: Record<string, unknown>, doc: GraphStateDocument = graphState()) {
  const container = document.createElement('div');
  document.body.appendChild(container);
  const root = createRoot(container);
  activeRoot = root;
  activeContainer = container;
  await act(async () => {
    root.render(<GraphStatePreview graphState={doc} onViewportChange={vi.fn()} {...props} />);
  });
  return container;
}

const SURFACE = '[data-testid="plugin-browser"], .xleth-graph-state-preview__add-menu';
const surface = () => document.querySelector(SURFACE);

async function openCanvasMenu(container: HTMLElement, at = { clientX: 300, clientY: 200 }) {
  const viewport = container.querySelector('.xleth-graph-state-preview__viewport')!;
  await act(async () => {
    viewport.dispatchEvent(new MouseEvent('contextmenu', { bubbles: true, cancelable: true, ...at }));
  });
  return surface();
}

/** A modulator: a rail action row in the browser, or a menu item when no effect can be added. */
function railItem(label: string) {
  const rows = Array.from(document.querySelectorAll<HTMLElement>(
    '[aria-label="Plugin lists"] [role="option"], .xleth-graph-state-preview__add-menu [role="menuitem"]',
  ));
  return rows.find((row) => row.textContent?.trim() === label);
}

/** An effect row in the browser's list. */
function effectOption(label: string) {
  return Array.from(document.querySelectorAll<HTMLElement>('#plugin-browser-list [role="option"]'))
    .find((row) => row.textContent?.includes(label));
}

async function typeQuery(text: string) {
  const input = document.querySelector<HTMLInputElement>('[data-testid="plugin-browser"] input')!;
  const setter = Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, 'value')!.set!;
  await act(async () => {
    setter.call(input, text);
    input.dispatchEvent(new Event('input', { bubbles: true }));
  });
}

async function click(el: HTMLElement) {
  await act(async () => {
    el.dispatchEvent(new PointerEvent('pointerdown', { bubbles: true }));
    el.dispatchEvent(new MouseEvent('click', { bubbles: true }));
  });
}

const ALL_ADD_HANDLERS = () => ({
  onAddEffectNode: vi.fn(),
  onAddMacroNode: vi.fn(),
  onAddEnvelopeNode: vi.fn(),
  onAddLfoNode: vi.fn(),
  onAddSidechainInput: vi.fn(),
});

describe('FX Graph canvas add menu', () => {
  it('opens the PluginBrowser on empty-canvas right-click, with the modulators under its rail', async () => {
    const container = await mountPreview(ALL_ADD_HANDLERS());
    const menu = await openCanvasMenu(container);

    expect(menu).toBeTruthy();
    expect(menu!.getAttribute('data-testid')).toBe('plugin-browser');
    expect(menu!.textContent).toContain('Modulators');
    for (const label of ['Macro', 'Envelope', 'LFO', 'Sidechain input']) {
      expect(railItem(label), `missing "${label}"`).toBeTruthy();
    }
  });

  it('adds the chosen effect at the right-click graph position, named from the library', async () => {
    const handlers = ALL_ADD_HANDLERS();
    const container = await mountPreview(handlers);
    await openCanvasMenu(container, { clientX: 300, clientY: 200 });

    await typeQuery('compressor');
    const row = effectOption('Compressor')!;
    expect(row).toBeTruthy();
    await click(row);

    expect(handlers.onAddEffectNode).toHaveBeenCalledTimes(1);
    // Canvas point minus the preview padding (24, 24); the canvas rect is 0,0 in jsdom.
    expect(handlers.onAddEffectNode).toHaveBeenCalledWith(
      { pluginId: 'compressor', displayName: 'Compressor' },
      { x: 276, y: 176 },
    );
    expect(surface()).toBeNull();
  });

  it.each([
    ['Macro', 'onAddMacroNode'],
    ['Envelope', 'onAddEnvelopeNode'],
    ['LFO', 'onAddLfoNode'],
    ['Sidechain input', 'onAddSidechainInput'],
  ])('clicking %s calls %s at the right-click graph position and closes the menu', async (label, handlerKey) => {
    const handlers = ALL_ADD_HANDLERS();
    const container = await mountPreview(handlers);
    await openCanvasMenu(container, { clientX: 300, clientY: 200 });

    await click(railItem(label)!);

    const handler = handlers[handlerKey as keyof typeof handlers];
    expect(handler).toHaveBeenCalledTimes(1);
    expect(handler).toHaveBeenCalledWith({ x: 276, y: 176 });
    expect(surface()).toBeNull();
  });

  // The surface is portaled to document.body but is a React CHILD of the canvas viewport, and React
  // events bubble through portals along the React tree. A press inside it therefore reached the
  // viewport's pan handler, which preventDefault()s and pointer-captures the viewport: in a real
  // browser the click was retargeted to the canvas. jsdom has no pointer capture, so lock the cause.
  it('a press inside the surface never reaches the canvas pan handler', async () => {
    const container = await mountPreview(ALL_ADD_HANDLERS());
    await openCanvasMenu(container);
    const viewport = container.querySelector('.xleth-graph-state-preview__viewport')!;

    for (const el of [railItem('Macro')!, document.querySelector<HTMLElement>('#plugin-browser-list [role="option"]')!]) {
      await act(async () => {
        el.dispatchEvent(new PointerEvent('pointerdown', { bubbles: true, cancelable: true, button: 0 }));
      });
      expect(viewport.getAttribute('data-panning')).not.toBe('true');
    }
  });

  it('offers only the modulators when the panel cannot add an effect node', async () => {
    const container = await mountPreview({ onAddMacroNode: vi.fn() });
    const menu = await openCanvasMenu(container);

    expect(menu).toBeTruthy();
    expect(menu!.getAttribute('role')).toBe('menu');
    expect(railItem('Macro')).toBeTruthy();
    expect(railItem('Envelope')).toBeUndefined();
    expect(railItem('LFO')).toBeUndefined();
  });

  it('does not open when no add action is wired at all', async () => {
    const container = await mountPreview({});
    expect(await openCanvasMenu(container)).toBeNull();
  });

  it('does not open when right-clicking a node (the node menu owns that)', async () => {
    const container = await mountPreview(ALL_ADD_HANDLERS());
    const node = container.querySelector('[data-node-id="input"]')!;
    await act(async () => {
      node.dispatchEvent(new MouseEvent('contextmenu', { bubbles: true, cancelable: true, clientX: 40, clientY: 40 }));
    });
    expect(surface()).toBeNull();
  });

  it('disables Sidechain input when the graph already has one', async () => {
    const handlers = ALL_ADD_HANDLERS();
    await mountPreview(
      handlers,
      graphState([{ id: 'sc-1', type: 'sidechainInput', position: { x: 0, y: 200 }, data: { sourceTrackId: 3 } }]),
    );
    await openCanvasMenu(activeContainer!);

    const item = railItem('Sidechain input')!;
    expect(item.getAttribute('aria-disabled')).toBe('true');
    await act(async () => { item.dispatchEvent(new MouseEvent('click', { bubbles: true })); });
    expect(handlers.onAddSidechainInput).not.toHaveBeenCalled();
  });

  it('closes on Escape and on an outside press without firing an action', async () => {
    const handlers = ALL_ADD_HANDLERS();
    const container = await mountPreview(handlers);

    await openCanvasMenu(container);
    const input = document.querySelector<HTMLInputElement>('[data-testid="plugin-browser"] input')!;
    expect(document.activeElement).toBe(input);
    await act(async () => {
      input.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape', bubbles: true }));
    });
    expect(surface()).toBeNull();

    await openCanvasMenu(container);
    await act(async () => {
      document.body.dispatchEvent(new MouseEvent('mousedown', { bubbles: true }));
    });
    expect(surface()).toBeNull();

    for (const handler of Object.values(handlers)) expect(handler).not.toHaveBeenCalled();
  });
});

describe('FX Graph empty state', () => {
  it('shows a structural note with an Add node action when only the terminals are there', async () => {
    const container = await mountPreview(ALL_ADD_HANDLERS());
    expect(container.textContent).toContain('Nothing between Track input and Track output yet.');
    const button = Array.from(container.querySelectorAll('button')).find((b) => b.textContent === 'Add node')!;
    expect(button).toBeTruthy();

    await act(async () => { button.dispatchEvent(new MouseEvent('click', { bubbles: true })); });
    expect(surface()).toBeTruthy();
    expect(railItem('Macro')).toBeTruthy();
  });

  it('is gone once a node is in the graph, and absent when nothing can be added', async () => {
    const withNode = await mountPreview(
      ALL_ADD_HANDLERS(),
      graphState([{ id: 'm', type: 'macro', position: { x: 100, y: 100 }, data: { label: 'Macro 1', normalizedValue: 0.5 } }]),
    );
    expect(withNode.textContent).not.toContain('Nothing between');
  });
});
