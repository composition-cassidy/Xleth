// @vitest-environment jsdom
import React, { act } from 'react'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { createRoot } from 'react-dom/client'
import GeneratedMediaDialog from './GeneratedMediaDialog.jsx'

// jsdom has no canvas, so the drawing and the font list are stood in for.
vi.mock('./textSource.js', async (original) => ({
  ...(await original()),
  drawText: vi.fn(),
  installedFonts: vi.fn(async () => ['Arial', 'Impact']),
  isFontInstalled: vi.fn((name) => name !== 'Gone Sans'),
}))

globalThis.IS_REACT_ACT_ENVIRONMENT = true

const RECIPE = {
  text: 'two\nlines', font: 'Impact', size: 200, bold: false, italic: true, align: 'right',
  color: '#ff000080', outlineColor: '#00ff00ff', outlineWidth: 12,
  shadow: true, shadowColor: '#0000ffff', shadowDistance: 24,
}
const FRAME = { width: 1280, height: 720 }

let container
let root
beforeEach(() => {
  container = document.createElement('div')
  document.body.appendChild(container)
  root = createRoot(container)
})
afterEach(() => {
  act(() => root.unmount())
  container.remove()
  document.body.innerHTML = ''
})

async function renderDialog(props) {
  await act(async () => {
    root.render(<GeneratedMediaDialog frame={FRAME} onCreate={() => {}} onClose={() => {}} {...props} />)
  })
}

const q = (sel) => document.body.querySelector(sel)
const button = (text) => Array.from(document.body.querySelectorAll('button')).find((b) => b.textContent.trim() === text)
const checkbox = (text) => Array.from(document.body.querySelectorAll('label')).find((l) => l.textContent.trim() === text).querySelector('input')
const radio = (text) => Array.from(document.body.querySelectorAll('[role="radio"]')).find((b) => b.textContent.trim() === text)

// React tracks the value itself; the native setter makes it see the change.
async function type(el, value) {
  await act(async () => {
    Object.getOwnPropertyDescriptor(Object.getPrototypeOf(el), 'value').set.call(el, value)
    el.dispatchEvent(new Event('input', { bubbles: true }))
  })
}

describe('GeneratedMediaDialog text', () => {
  it('does not add an empty text', async () => {
    const onCreate = vi.fn()
    await renderDialog({ onCreate })
    await act(async () => radio('Text').click())
    expect(button('Add to project').disabled).toBe(true)
    await type(q('textarea'), '   \n ')
    expect(button('Add to project').disabled).toBe(true)
    await type(q('textarea'), 'OMG')
    expect(button('Add to project').disabled).toBe(false)
    await act(async () => button('Add to project').click())
    expect(onCreate).toHaveBeenCalledWith({
      kind: 'text', width: 1280, height: 720,
      recipe: expect.objectContaining({ text: 'OMG', size: 80, font: 'Arial' }),
    })
  })

  it('fills every field when editing, and saves what it was given', async () => {
    const onCreate = vi.fn()
    await renderDialog({ onCreate, edit: { recipe: RECIPE } })
    expect(q('h2').textContent).toBe('Edit text')
    expect(radio('Solid colour')).toBeUndefined()
    expect(q('textarea').value).toBe('two\nlines')
    expect(q('[aria-label="Font"]').textContent).toContain('Impact')
    expect(checkbox('Bold').checked).toBe(false)
    expect(checkbox('Italic').checked).toBe(true)
    expect(checkbox('Shadow').checked).toBe(true)
    expect(radio('Right').getAttribute('aria-checked')).toBe('true')
    for (const [label, value] of [['Size', '200'], ['Outline width', '12'], ['Shadow distance', '24'], ['Text colour opacity', '50']]) {
      expect(q(`[aria-label="${label}"]`).getAttribute('aria-valuenow'), label).toBe(value)
    }
    for (const [label, hex] of [['Text colour', '#ff0000'], ['Outline colour', '#00ff00'], ['Shadow colour', '#0000ff']]) {
      expect(q(`input[type="color"][aria-label="${label}"]`).value, label).toBe(hex)
    }
    expect(q('[role="alert"]')).toBeNull()
    await act(async () => button('Save').click())
    expect(onCreate).toHaveBeenCalledWith({ kind: 'text', recipe: RECIPE, width: 1280, height: 720 })
  })

  it('jumps to a font by typing its name in the open list', async () => {
    await renderDialog({ edit: { recipe: { ...RECIPE, font: 'Arial' } } })
    const font = q('[aria-label="Font"]')
    const press = (key) => act(async () => { font.dispatchEvent(new KeyboardEvent('keydown', { key, bubbles: true })) })
    await act(async () => font.click())
    await press('i')
    await press('m')
    await press('Enter')
    expect(font.textContent).toContain('Impact')
  })

  it('names a missing font before the text is replaced, and keeps it chosen', async () => {
    await renderDialog({ edit: { recipe: { ...RECIPE, font: 'Gone Sans' } } })
    expect(q('[role="alert"]').textContent).toContain('Gone Sans')
    expect(q('[aria-label="Font"]').textContent).toContain('Gone Sans')
  })
})
