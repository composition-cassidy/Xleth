import { Button, Dialog, DialogText } from '../ui-kit'

// The in-app replacement for window.confirm. window.confirm is a native modal:
// it takes focus away from the window, which paused the preview until the next
// click (issue #26). Same imperative-promise shape as showAutomationDeleteConfirm.

function ConfirmDialog({ title, text, confirmLabel, cancelLabel, altLabel, onConfirm, onAlt, onCancel }) {
  return (
    <Dialog
      title={title}
      width="sm"
      onClose={onCancel}
      onEnter={altLabel ? undefined : onConfirm}
      actions={
        <>
          <Button size="lg" onClick={onCancel} data-autofocus>{cancelLabel}</Button>
          {altLabel ? <Button size="lg" onClick={onAlt}>{altLabel}</Button> : null}
          <Button size="lg" variant="danger" onClick={onConfirm}>{confirmLabel}</Button>
        </>
      }
    >
      <DialogText>{text}</DialogText>
    </Dialog>
  )
}

/**
 * Resolves true (confirmed) or false (cancelled). Callable outside React.
 * `altLabel` adds a second way to go ahead, between the two; it resolves 'alt'.
 */
export function showConfirm({ title, text, confirmLabel = 'Delete', cancelLabel = 'Cancel', altLabel }) {
  return new Promise((resolve) => {
    const container = document.createElement('div')
    document.body.appendChild(container)
    import('react-dom/client').then(({ createRoot }) => {
      const root = createRoot(container)
      const done = (result) => {
        root.unmount()
        container.remove()
        resolve(result)
      }
      root.render(
        <ConfirmDialog title={title} text={text} confirmLabel={confirmLabel} cancelLabel={cancelLabel} altLabel={altLabel}
          onConfirm={() => done(true)} onAlt={() => done('alt')} onCancel={() => done(false)} />
      )
    })
  })
}
