// @vitest-environment jsdom
// Page text must not be selectable: a highlight left by Ctrl+A or a canvas drag turns the
// next clip drag into a native text drag, and the timeline never sees the mouseup.
import { describe, it, expect } from 'vitest';
import { readFileSync } from 'node:fs';
import path from 'node:path';

const src = (file) => readFileSync(path.resolve(__dirname, '../..', file), 'utf8');

describe('text selection', () => {
  it('is off for page text and on for text fields', () => {
    const style = document.createElement('style');
    // jsdom's cascade skips @layer blocks, so feed it the rules inside.
    style.textContent = src('ui-kit/selection.css').replace(/^@layer \w+ \{$|^\}$/gm, '');
    document.head.appendChild(style);
    document.body.innerHTML = '<span></span><input><textarea></textarea><div contenteditable="true"></div>';
    const select = (selector) => getComputedStyle(document.querySelector(selector)).getPropertyValue('user-select');

    expect(select('body')).toBe('none');
    for (const field of ['input', 'textarea', '[contenteditable]']) expect(select(field)).toBe('text');
  });

  it('is loaded by the app entry', () => {
    expect(src('main.jsx')).toMatch(/^import '\.\/ui-kit\/selection\.css'/m);
  });
});
