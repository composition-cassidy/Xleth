import { PANEL_IDS, type PanelId } from '../registry/panelCatalog';
import { usePanelRegistry } from '../registry/PanelRegistry';

export type EditorCommandId = 'deleteSelected' | 'undo' | 'redo';
export type EditorCommandHandler = () => void | boolean | Promise<void | boolean>;

const editorCommands = new Map<EditorCommandId, Map<PanelId, EditorCommandHandler>>();

function resolveFocusedEditorPanel(): PanelId | null {
  const { panels } = usePanelRegistry.getState();
  return PANEL_IDS.find((id) => panels[id].focused && !panels[id].hidden) ?? null;
}

export function registerEditorCommand(
  panelId: PanelId,
  commandId: EditorCommandId,
  handler: EditorCommandHandler,
): () => void {
  let panelHandlers = editorCommands.get(commandId);
  if (!panelHandlers) {
    panelHandlers = new Map();
    editorCommands.set(commandId, panelHandlers);
  }
  panelHandlers.set(panelId, handler);

  return () => {
    const currentHandlers = editorCommands.get(commandId);
    if (!currentHandlers || currentHandlers.get(panelId) !== handler) return;
    currentHandlers.delete(panelId);
    if (currentHandlers.size === 0) editorCommands.delete(commandId);
  };
}

/** The panel the Edit menu's command would act on now, or null when no panel can take it. */
export function editorCommandTarget(commandId: EditorCommandId): PanelId | null {
  const panelId = resolveFocusedEditorPanel();
  return panelId && editorCommands.get(commandId)?.has(panelId) ? panelId : null;
}

// What each editor has selected, in words ("4 notes selected"), for the hint bar's "Keys:"
// line. Read when the pointer crosses into another element, never per frame.
const selectionSummaries = new Map<PanelId, () => string | null>();

export function registerSelectionSummary(panelId: PanelId, summary: () => string | null): () => void {
  selectionSummaries.set(panelId, summary);
  return () => { if (selectionSummaries.get(panelId) === summary) selectionSummaries.delete(panelId); };
}

export function selectionSummary(panelId: PanelId): string | null {
  try { return selectionSummaries.get(panelId)?.() ?? null; } catch { return null; }
}

export async function runEditorCommand(
  commandId: EditorCommandId,
  panelId: PanelId | null = resolveFocusedEditorPanel(),
): Promise<boolean> {
  if (!panelId) return false;
  const handler = editorCommands.get(commandId)?.get(panelId);
  if (!handler) return false;
  const result = await handler();
  return result !== false;
}

export function clearEditorCommandsForTest(): void {
  editorCommands.clear();
}
