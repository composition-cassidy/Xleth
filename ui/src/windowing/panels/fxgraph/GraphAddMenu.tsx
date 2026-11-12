import React from 'react';
import PluginBrowser from '../../../components/plugins/PluginBrowser.jsx';
import { displayNameForPick, pluginIdForPick } from '../../../plugins/pickInsert.js';
import TrackContextMenu from '../../../components/timeline/TrackContextMenu.jsx';

// The FX Graph's "add a node" surface (P5). Effects come from the one PluginBrowser popover,
// the same component the Devices chain and the Mixer chain open, so there is ONE picker with
// several entry points. The modulators and the sidechain input are not effects: they are listed
// under the browser's rail (its `actions`), since only a graph has them. The panel turns the
// choice into a graph-owned node at the right-click's position.

export interface GraphEffectSelection {
  pluginId: string;
  displayName: string;
}

export interface GraphModulatorAction {
  key: string;
  label: string;
  disabled?: boolean;
  onSelect: () => void;
}

interface PickedFamily {
  familyKey: string;
  displayName: string;
  isStock: boolean;
}

export default function GraphAddMenu({
  x,
  y,
  onClose,
  onAddEffect,
  modulators = [],
}: {
  x: number;
  y: number;
  onClose: () => void;
  onAddEffect?: ((selection: GraphEffectSelection) => void) | null;
  modulators?: GraphModulatorAction[];
}) {
  // The surface renders into document.body, but React delivers its events up the REACT tree, and
  // this component is mounted inside the canvas viewport. Without this boundary a press inside it
  // reaches the viewport's pan handler, which preventDefault()s and pointer-captures the canvas,
  // so the browser retargets the click to the canvas: nothing fires and nothing closes.
  // display:contents keeps the wrapper out of layout.
  const stop = (event: React.SyntheticEvent) => event.stopPropagation();
  const anchor = React.useMemo(() => ({ left: x, top: y, right: x, bottom: y }), [x, y]);
  const handlePick = React.useCallback((family: PickedFamily, variant: unknown) => {
    const pluginId = pluginIdForPick(family, variant);
    if (!pluginId || !onAddEffect) return;
    onAddEffect({ pluginId, displayName: displayNameForPick(family) ?? pluginId });
  }, [onAddEffect]);

  return (
    <div
      style={{ display: 'contents' }}
      onPointerDown={stop}
      onPointerUp={stop}
      onPointerCancel={stop}
      onMouseDown={stop}
      onWheel={stop}
      onDoubleClick={stop}
      onContextMenu={stop}
    >
      {onAddEffect ? (
        <PluginBrowser anchor={anchor} onPick={handlePick} onClose={onClose} actions={modulators} />
      ) : (
        // A graph that cannot take an effect node still offers its modulators.
        <TrackContextMenu
          x={x}
          y={y}
          onClose={onClose}
          items={[
            { label: 'Modulators', disabled: true },
            ...modulators.map((m) => ({ label: m.label, disabled: m.disabled, onClick: m.onSelect })),
          ]}
          menuClassName="xleth-graph-state-preview__add-menu"
        />
      )}
    </div>
  );
}
