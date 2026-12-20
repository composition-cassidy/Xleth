import { describe, expect, it } from 'vitest';
import { floatingPanelKey, visibleFloatingKey } from '../AppShell';
import { usePanelRegistry } from '../registry/PanelRegistry';

// Opening a window clamps it to the work area. The shell does that when this key
// changes, so it has to change when a hidden window is shown (the Sampler used to
// open partly off a 1366 px screen).
describe('visibleFloatingKey', () => {
  it('changes when a hidden floating window opens, unlike the mounted list', () => {
    const base = usePanelRegistry.getState().panels;
    const closed = { ...base, sampler: { ...base.sampler, mode: 'floating' as const, hidden: true } };
    const open = { ...base, sampler: { ...base.sampler, mode: 'floating' as const, hidden: false } };
    expect(floatingPanelKey(closed)).toBe(floatingPanelKey(open));
    expect(visibleFloatingKey(closed).split('|')).not.toContain('sampler');
    expect(visibleFloatingKey(open).split('|')).toContain('sampler');
  });
});
