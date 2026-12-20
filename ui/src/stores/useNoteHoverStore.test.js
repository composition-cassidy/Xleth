import { beforeEach, describe, expect, it } from 'vitest'
import useNoteHoverStore from './useNoteHoverStore.js'

const store = () => useNoteHoverStore.getState()

beforeEach(() => store().clear())

describe('shared note hover', () => {
  it('holds one { patternId, noteId } and notifies only when it changes', () => {
    let notified = 0
    const off = useNoteHoverStore.subscribe(() => { notified++ })
    store().setHover(3, 7)
    store().setHover(3, 7)          // the pointer moved inside the same note
    expect(store().hover).toEqual({ patternId: 3, noteId: 7 })
    expect(notified).toBe(1)
    store().setHover(4, 7)          // same note id, another pattern: a different note
    expect(notified).toBe(2)
    off()
  })

  it('clears on a missing id, and stays quiet when already clear', () => {
    let notified = 0
    store().setHover(3, 7)
    const off = useNoteHoverStore.subscribe(() => { notified++ })
    store().setHover(3, null)
    store().setHover(null, 7)
    store().clear()
    expect(store().hover).toBeNull()
    expect(notified).toBe(1)
    off()
  })

  it('a view going away clears only its own pattern', () => {
    store().setHover(3, 7)
    store().clear(9)
    expect(store().hover).toEqual({ patternId: 3, noteId: 7 })
    store().clear(3)
    expect(store().hover).toBeNull()
  })
})
