import { Button, Dialog, DialogText } from '../ui-kit'

// The in-app replacement for window.confirm. window.confirm is a native modal:
// it takes focus away from the window, which paused the preview until the next
// click (issue #26). Same imperative-promise shape as showAutomationDeleteConfirm.

function ConfirmDialog({ title, text, confirmLabel, cancelLabel, onConfirm, onCancel }) {
  return (
    <Dialog
      title={title}
      width="sm"
      onClose={onCancel}
      onEnter={onConfirm}
      actions={
        <>
          <Button size="lg" onClick={onCancel} data-autofocus>{cancelLabel}</Button>
          <Button size="lg" variant="danger" onClick={onConfirm}>{confirmLabel}</Button>
        </>
      }
    >
      <DialogText>{text}</DialogText>
    </Dialog>
  )
}

/** Resolves true (confirmed) or false (cancelled). Callable outside React. */
export function showConfirm({ title, text, confirmLabel = 'Delete', cancelLabel = 'Cancel' }) {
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
        <ConfirmDialog title={title} text={text} confirmLabel={confirmLabel} cancelLabel={cancelLabel}
          onConfirm={() => done(true)} onCancel={() => done(false)} />
      )
    })
  })
}
