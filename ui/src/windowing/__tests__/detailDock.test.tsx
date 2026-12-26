import React from 'react';
import { renderToStaticMarkup } from 'react-dom/server';
import { beforeEach, describe, expect, it } from 'vitest';
import {
  DetailDock,
  detailDockKey,
  parseDetailDockKey,
  popOutDetailTab,
} from '../components/DetailDock';
import { PanelFrame } from '../components/PanelFrame';
import { usePanelRegistry } from '../registry/PanelRegistry';
import { DETAIL_DOCK_TAB_IDS, PANEL_CATALOG, type PanelId } from '../registry/panelCatalog';

function reset() {
  usePanelRegistry.getState().resetLayout();
}

const tabs = () => parseDetailDockKey(detailDockKey(usePanelRegistry.getState().panels));
const stateOf = (id: PanelId) => tabs().find((tab) => tab.id === id)?.state;
const openTabs = () => tabs().filter((tab) => tab.state === 'open').map((tab) => tab.id);

// A station button in the top bar, an F-key: both call this.
const toggle = (id: PanelId) => usePanelRegistry.getState().togglePanel(id);
// A floating window's "Return to dock" control.
const returnToDock = (id: PanelId) => usePanelRegistry.getState().dockPanel(id, 'bottom');

function renderDock() {
  return renderToStaticMarkup(
    <DetailDock renderPanel={(id) => <PanelFrame id={id}><div>{`${id} body`}</div></PanelFrame>} />,
  );
}

describe('detail dock', () => {
  beforeEach(reset);

  it('knows Devices, Mixer, Piano Roll, Sampler, FX Graph and takes no room while collapsed', () => {
    expect(DETAIL_DOCK_TAB_IDS).toEqual(['devices', 'mixer', 'pianoRoll', 'sampler', 'fxGraph']);
    expect(tabs().map((tab) => tab.id)).toEqual(DETAIL_DOCK_TAB_IDS);
    expect(openTabs()).toEqual([]);

    const html = renderDock();
    expect(html).toContain('data-dock-state="collapsed"');
    expect(html).not.toContain('<button');
    expect(html).not.toContain('xleth-detail-dock-body');
  });

  it('a station toggle opens its panel; toggling it again collapses the dock', () => {
    toggle('mixer');
    expect(openTabs()).toEqual(['mixer']);

    toggle('mixer');
    expect(openTabs()).toEqual([]);
    expect(stateOf('mixer')).toBe('docked');
  });

  it('shows one panel at a time', () => {
    toggle('mixer');
    toggle('fxGraph');
    expect(openTabs()).toEqual(['fxGraph']);
    expect(stateOf('mixer')).toBe('docked');
  });

  it('pops the open panel out into a window and takes it back', () => {
    toggle('mixer');
    popOutDetailTab('mixer');

    const panels = usePanelRegistry.getState().panels;
    expect(panels.mixer.mode).toBe('floating');
    expect(panels.mixer.hidden).toBe(false);
    expect(stateOf('mixer')).toBe('popped');
    expect(openTabs()).toEqual([]);

    returnToDock('mixer');
    expect(openTabs()).toEqual(['mixer']);
  });

  it('a popped-out window that was closed reopens as a window', () => {
    popOutDetailTab('pianoRoll');
    toggle('pianoRoll');
    expect(stateOf('pianoRoll')).toBe('stowed');

    toggle('pianoRoll');
    expect(stateOf('pianoRoll')).toBe('popped');
  });

  it('the Sampler toggle opens the Sampler in its own window, not in the dock', () => {
    expect(PANEL_CATALOG.sampler.opensFloating).toBe(true);
    expect(stateOf('sampler')).toBe('stowed');

    toggle('sampler');
    const { sampler } = usePanelRegistry.getState().panels;
    expect(sampler.mode).toBe('floating');
    expect(sampler.hidden).toBe(false);
    expect(stateOf('sampler')).toBe('popped');
    // The dock itself stays as it was: opening the window does not expand it.
    expect(openTabs()).toEqual([]);

    // Closed, it comes back as a window again.
    toggle('sampler');
    expect(stateOf('sampler')).toBe('stowed');
    toggle('sampler');
    expect(usePanelRegistry.getState().panels.sampler.mode).toBe('floating');
    expect(stateOf('sampler')).toBe('popped');
  });

  it('an opener that hands over a region still opens the Sampler window', () => {
    usePanelRegistry.getState().openPanel('sampler', { regionId: 3 });
    expect(usePanelRegistry.getState().panels.sampler.mode).toBe('floating');
  });

  it('a Sampler the user docks stays docked until they pop it out again', () => {
    toggle('sampler');
    returnToDock('sampler');
    expect(usePanelRegistry.getState().panels.sampler.mode).toBe('docked');
    expect(openTabs()).toEqual(['sampler']);

    // Collapsed and reopened, it opens in the dock: the choice is kept.
    toggle('sampler');
    expect(stateOf('sampler')).toBe('docked');
    toggle('sampler');
    expect(openTabs()).toEqual(['sampler']);

    popOutDetailTab('sampler');
    expect(usePanelRegistry.getState().panels.sampler.mode).toBe('floating');
  });

  it('the Sampler window is resizable and can be maximized', () => {
    const entry = PANEL_CATALOG.sampler as { resizable?: boolean; minWidth: number; minHeight: number };
    expect(entry.resizable).not.toBe(false);
    expect(entry.minWidth).toBeGreaterThanOrEqual(560);
    toggle('sampler');
    usePanelRegistry.getState().maximizePanel('sampler');
    expect(usePanelRegistry.getState().panels.sampler.mode).toBe('maximized');
    const html = renderToStaticMarkup(<PanelFrame id="sampler"><div /></PanelFrame>);
    expect(html).toContain('aria-label="Restore Sampler"');
  });

  it('renders an open station with no titlebar and no header, only pop out and focus', () => {
    toggle('mixer');
    const html = renderDock();
    expect(html).toContain('data-dock-state="open"');
    expect(html).toContain('id="xleth-detail-dock-body"');
    expect(html).toContain('mixer body');
    expect(html).not.toContain(`>${PANEL_CATALOG.mixer.title}</span>`);
    expect(html).toContain('data-bare="true"');
    expect(html).toContain('aria-label="Focus the dock"');
    expect(html).not.toContain('xleth-windowing-titlebar');
    expect(html).toContain(`aria-label="Pop out ${PANEL_CATALOG.mixer.title}"`);
  });

  it('a panel dragged to the bottom edge is listed while it is open', () => {
    usePanelRegistry.getState().dockPanel('preview', 'bottom');
    expect(tabs().map((tab) => tab.id)).toEqual([...DETAIL_DOCK_TAB_IDS, 'preview']);
    expect(openTabs()).toEqual(['preview']);
  });
});

describe('docked chrome and pop-outs', () => {
  beforeEach(reset);

  it('a docked panel renders no titlebar; its floating window does', () => {
    usePanelRegistry.getState().applyPreset('xleth-arrange');
    const docked = renderToStaticMarkup(<PanelFrame id="inspector"><div /></PanelFrame>);
    expect(docked).toContain('data-panel-mode="docked"');
    expect(docked).not.toContain('xleth-windowing-titlebar');

    usePanelRegistry.getState().undockPanel('inspector', 20, 20);
    const floating = renderToStaticMarkup(<PanelFrame id="inspector"><div /></PanelFrame>);
    expect(floating).toContain('xleth-windowing-titlebar');
    expect(floating).toContain('aria-label="Return Inspector to the dock"');
  });

  it('a station window has no title bar, only its buttons; rolled up, it is a title bar again', () => {
    const render = () => renderToStaticMarkup(<PanelFrame id="mixer"><div /></PanelFrame>);
    toggle('mixer');
    popOutDetailTab('mixer');
    let html = render();
    expect(html).toContain('data-bare="true"');
    expect(html).not.toContain('xleth-windowing-titlebar');
    for (const label of ['Move Mixer', 'Return Mixer to the dock', 'Collapse Mixer', 'Maximize Mixer', 'Close Mixer']) {
      expect(html).toContain(`aria-label="${label}"`);
    }

    usePanelRegistry.getState().toggleCollapsePanel('mixer');
    html = render();
    expect(html).toContain('xleth-windowing-titlebar');
    expect(html).not.toContain('data-bare');
  });

  it('the popped-out Preview returns to its own slot, left of the Inspector', async () => {
    usePanelRegistry.getState().applyPreset('xleth-arrange');
    const { popOutPreview } = await import('../panels/PreviewPanel');
    popOutPreview();
    expect(usePanelRegistry.getState().panels.preview.mode).toBe('floating');

    const { docked } = usePanelRegistry.getState().panels.preview;
    usePanelRegistry.getState().dockPanel('preview', 'top', docked.orderInRegion);
    const panels = usePanelRegistry.getState().panels;
    expect(panels.preview.docked.orderInRegion).toBe(0);
    expect(panels.inspector.docked.orderInRegion).toBe(1);
  });

  it('in Compose a popped-out Preview offers to return to the left region, not to a top row', async () => {
    const { popOutPreview } = await import('../panels/PreviewPanel');
    popOutPreview();
    const { preview } = usePanelRegistry.getState().panels;
    expect(preview.mode).toBe('floating');
    // Undocking keeps the region the panel sat in; the title bar's return control reads it.
    expect(preview.docked.region).toBe('left');
    const floating = renderToStaticMarkup(<PanelFrame id="preview"><div /></PanelFrame>);
    expect(floating).toContain('aria-label="Return Preview to the dock"');
  });
});
