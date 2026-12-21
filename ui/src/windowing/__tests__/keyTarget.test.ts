import { beforeEach, describe, expect, it, vi } from 'vitest';
import {
  clearEditorCommandsForTest,
  editorCommandTarget,
  registerEditorCommand,
  registerSelectionSummary,
  runEditorCommand,
  selectionSummary,
} from '../managers/EditorCommandRegistry';
import { createInitialPanelStates, usePanelRegistry } from '../registry/PanelRegistry';
import { editDropdownItems } from '../../components/TitleBar.jsx';

// The Edit menu names the panel its Delete acts on, from the same lookup it runs with, and the
// hint bar's "Keys:" line reads each editor's selection in words.
describe('Edit menu target and selection summaries', () => {
  beforeEach(() => {
    usePanelRegistry.setState({ panels: createInitialPanelStates() });
    clearEditorCommandsForTest();
  });

  it('Delete is labelled with the panel it will act on', async () => {
    const roll = vi.fn();
    registerEditorCommand('timeline', 'deleteSelected', vi.fn());
    registerEditorCommand('pianoRoll', 'deleteSelected', roll);
    usePanelRegistry.getState().openPanel('pianoRoll');
    expect(editorCommandTarget('deleteSelected')).toBe('pianoRoll');
    const del = editDropdownItems().find((i) => i.action === 'Delete');
    expect(del.label).toBe('Delete in Piano Roll');
    expect(del.disabled).toBe(false);
    await runEditorCommand('deleteSelected');
    expect(roll).toHaveBeenCalledTimes(1);
  });

  it('with no editor able to delete, Delete says so by being disabled', () => {
    expect(editorCommandTarget('deleteSelected')).toBeNull();
    const del = editDropdownItems().find((i) => i.action === 'Delete');
    expect(del).toMatchObject({ label: 'Delete', disabled: true });
  });

  it('reads a registered selection summary, and forgets it on unregister', () => {
    const off = registerSelectionSummary('pianoRoll', () => '4 notes selected');
    expect(selectionSummary('pianoRoll')).toBe('4 notes selected');
    off();
    expect(selectionSummary('pianoRoll')).toBeNull();
    registerSelectionSummary('timeline', () => { throw new Error('stale'); });
    expect(selectionSummary('timeline')).toBeNull();
  });
});
