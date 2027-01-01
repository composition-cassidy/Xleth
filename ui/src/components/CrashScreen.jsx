import { Component } from 'react'
import { Button } from '../ui-kit'
import styles from './CrashScreen.module.css'

/**
 * Stands in for the whole interface when a render error takes it down. React unmounts
 * everything then, title bar included, while the engine keeps the project open.
 */
export default class CrashScreen extends Component {
  state = { error: null }

  static getDerivedStateFromError(error) {
    return { error: error ?? new Error('unknown') }
  }

  componentDidCatch(error, info) {
    // main.js writes lines with this prefix to startup.log.
    console.error(`[UI crash] ${error?.stack ?? error}${info?.componentStack ?? ''}`)
  }

  render() {
    const { error } = this.state
    if (!error) return this.props.children
    return (
      <div className={styles.screen} role="alert">
        <h1 className={styles.title}>The interface stopped working</h1>
        <p className={styles.text}>
          Your project is still open, unsaved changes included. Reload to carry on, then save.
        </p>
        <div className={styles.actions}>
          <Button variant="primary" autoFocus onClick={() => window.location.reload()}>Reload</Button>
          <Button onClick={() => window.xleth?.window?.close()}>Close XLETH</Button>
        </div>
        <code className={styles.detail}>{String(error?.message ?? error)}</code>
      </div>
    )
  }
}
