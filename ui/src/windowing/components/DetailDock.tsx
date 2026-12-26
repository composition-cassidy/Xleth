import React from 'react';
import type { CSSProperties, ReactNode } from 'react';
import { useShellLayoutStore } from '../layout/shellLayoutStore';
import { toggleDockFocus } from '../layout/dockFocus';
import { formatCombo } from '../managers/shortcutCatalog';
import { resolveCombo } from '../managers/shortcutOverrides';
import { DockSlotProvider } from '../contexts/DockSlotContext';
import { getRegisteredWorkAreaRect } from '../managers/DragManager';
import { useDockRegionResizePreview } from '../managers/DockRegionResizeManager';
import {
  DETAIL_DOCK_TAB_IDS,
  PANEL_CATALOG,
  WINDOW_PANEL_IDS,
  isDetailDockTab,
  isPanelId,
  type PanelId,
} from '../registry/panelCatalog';
import { usePanelRegistry, type PanelState, type PanelStateMap } from '../registry/PanelRegistry';
import { DockRegionResizer } from './DockRegionResizer';
import { isWindowDragSpot } from './PanelFrame';
import { MotionDiv, useAfterMount } from '../../ui-kit';
import styles from './DetailDock.module.css';
import { iconComponent } from '../../ui-kit/icons';

const IcCornersIn = iconComponent('corners-in');
const IcCornersOut = iconComponent('corners-out');
const IcPictureInPicture = iconComponent('picture-in-picture');

/**
 * Where a station's panel is right now.
 * - open:    docked here and showing; the dock is expanded on it.
 * - docked:  lives in the dock, currently closed.
 * - popped:  in its own floating (or maximized) window.
 * - stowed:  its pop-out window is closed.
 */
export type DetailTabState = 'open' | 'docked' | 'popped' | 'stowed';

function inDock(panel: PanelState): boolean {
  return panel.mode === 'docked' && panel.docked.region === 'bottom';
}

export function detailTabState(panel: PanelState): DetailTabState {
  if (inDock(panel)) return panel.hidden ? 'docked' : 'open';
  return panel.hidden ? 'stowed' : 'popped';
}

/**
 * Flat string of the dock's panels: "id:state" each. The catalog's stations are
 * always listed; any other window docked at the bottom (dragged there) joins
 * while it is open. A primitive key keeps the store subscription cheap.
 */
export function detailDockKey(panels: PanelStateMap): string {
  const extras = WINDOW_PANEL_IDS.filter((id) => (
    !DETAIL_DOCK_TAB_IDS.includes(id) && !panels[id].hidden && inDock(panels[id])
  ));
  return [...DETAIL_DOCK_TAB_IDS, ...extras]
    .map((id) => `${id}:${detailTabState(panels[id])}`)
    .join(',');
}

export function parseDetailDockKey(key: string): Array<{ id: PanelId; state: DetailTabState }> {
  if (key === '') return [];
  return key.split(',').flatMap((entry) => {
    const [id, state] = entry.split(':');
    return isPanelId(id) ? [{ id, state: state as DetailTabState }] : [];
  });
}

/**
 * Pop the docked panel out into its own window. The window's title bar returns it;
 * the top bar's station buttons show and hide it wherever it is.
 */
export function popOutDetailTab(id: PanelId): void {
  const registry = usePanelRegistry.getState();
  const panel = registry.panels[id];
  const area = getRegisteredWorkAreaRect();
  const fits = Number.isFinite(area.width) && Number.isFinite(area.height) && area.width > 0 && area.height > 0;
  // Centred in the work area; AppShell clamps it to the work area afterwards.
  const x = fits ? Math.max(0, Math.round((area.width - panel.floating.width) / 2)) : panel.floating.x;
  const y = fits ? Math.max(0, Math.round((area.height - panel.floating.height) / 3)) : panel.floating.y;
  registry.undockPanel(id, x, y);
}

export interface DetailDockProps {
  renderPanel: (id: PanelId) => ReactNode;
  /** Open height computed by the shell layout; replaces the stored size for rendering. */
  sizeOverride?: number;
}

export function DetailDock({ renderPanel, sizeOverride }: DetailDockProps) {
  const reactiveKey = usePanelRegistry((state) => detailDockKey(state.panels));
  const reactiveSize = usePanelRegistry((state) => state.dockRegionSizes.bottom);
  const isSSR = typeof window === 'undefined';
  const key = isSSR ? detailDockKey(usePanelRegistry.getState().panels) : reactiveKey;
  const committedSize = isSSR ? usePanelRegistry.getState().dockRegionSizes.bottom : reactiveSize;
  const preview = useDockRegionResizePreview('bottom');
  // A panel that appears after the dock first drew was chosen by the user: it may enter.
  const afterMount = useAfterMount();
  const focus = useShellLayoutStore((s) => s.focus);

  const openTab = parseDetailDockKey(key).find((tab) => tab.state === 'open') ?? null;
  const title = openTab ? PANEL_CATALOG[openTab.id].title : '';
  const size = sizeOverride ?? preview?.size ?? committedSize;
  // In focus mode the dock is the column (CSS), so it carries no fixed height.
  const focused = focus && openTab !== null;
  const dockStyle: CSSProperties | undefined = openTab && !focused ? { height: `${size}px` } : undefined;
  const focusCombo = formatCombo(resolveCombo('view.dockFocus'));

  // A station has no header: its pop-out and focus buttons sit in the panel's own top row, as in
  // its floating window. Any other window docked down here keeps a header to name it.
  const bare = openTab !== null && isDetailDockTab(openTab.id);
  const buttons = openTab ? (
    <>
      <button
        type="button"
        className={styles.popButton}
        aria-label={`Pop out ${title}`}
        data-hint={`Pop out ${title}`}
        onClick={() => popOutDetailTab(openTab.id)}
      >
        <IcPictureInPicture aria-hidden="true" />
      </button>
      <button
        type="button"
        className={styles.focusButton}
        aria-label={focused ? 'Restore layout' : 'Focus the dock'}
        aria-pressed={focused}
        data-hint={focused
          ? 'Restore the layout: bring back the Preview row and the arrangement'
          : 'Focus the dock: give it the whole centre column, hiding the Preview row and the arrangement'}
        data-hint-mods={`${focusCombo}, or double-click ${bare ? 'empty space in the top row' : 'the panel name'}`}
        onClick={toggleDockFocus}
      >
        {focused
          ? <IcCornersIn aria-hidden="true" />
          : <IcCornersOut aria-hidden="true" />}
      </button>
    </>
  ) : null;

  return (
    <section
      className={styles.dock}
      data-testid="xleth-detail-dock"
      data-dock-state={openTab ? 'open' : 'collapsed'}
      data-panel={openTab?.id}
      data-bare={bare ? 'true' : undefined}
      data-focus={focused ? 'true' : undefined}
      aria-label="Detail dock"
      style={dockStyle}
    >
      {openTab && !focused ? <DockRegionResizer region="bottom" currentSize={size} /> : null}
      {bare ? <div className={styles.tools}>{buttons}</div> : null}
      {openTab && !bare ? (
        <div className={styles.header}>
          <span
            className={styles.title}
            data-hint={`${title}: double-click to ${focused ? 'restore the layout' : 'give it the whole centre column'}`}
            onDoubleClick={toggleDockFocus}
          >
            {title}
          </span>
          {buttons}
        </div>
      ) : null}
      {openTab ? (
        <MotionDiv
          // key: a different station is a different panel, so the reveal replays (edit-loop channel:
          // it only moves in the lively tier, and never when the dock first draws).
          key={openTab.id}
          recipe="reveal"
          enter={afterMount}
          className={styles.body}
          id="xleth-detail-dock-body"
          role="region"
          aria-label={title}
          onDoubleClick={bare ? (e) => { if (isWindowDragSpot(e)) toggleDockFocus(); } : undefined}
        >
          <DockSlotProvider region="bottom" tabIds={[openTab.id]} activeId={openTab.id}>
            {renderPanel(openTab.id)}
          </DockSlotProvider>
        </MotionDiv>
      ) : null}
    </section>
  );
}

export default DetailDock;
