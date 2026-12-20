import { useEffect, useState } from 'react'
import { Button } from '../../ui-kit'
import { getPickerPath, openFilePicker } from '../filePicker/filePickerService.js'
import { SettingsRow, SettingsSection, SettingsValue } from './settingsKit.jsx'

// Read by electron-main/external-edit.js. Empty = whatever Windows opens .wav files with.
export const EXTERNAL_EDITOR_SETTING = 'externalAudioEditorPath'

const baseName = (p) => String(p || '').split(/[\\/]/).pop()

export default function ExternalEditorSetting() {
  const [path, setPath] = useState('')
  useEffect(() => {
    let alive = true
    Promise.resolve(window.xleth?.settings?.get?.(EXTERNAL_EDITOR_SETTING))
      .then((v) => { if (alive && typeof v === 'string') setPath(v) })
      .catch(() => {})
    return () => { alive = false }
  }, [])

  const save = async (next) => {
    await window.xleth?.settings?.set?.(EXTERNAL_EDITOR_SETTING, next)
    setPath(next)
  }
  const choose = async () => {
    const picked = getPickerPath(await openFilePicker({
      mode: 'openFile',
      title: 'Choose Audio Editor',
      subtitle: 'The program that opens when you choose Edit in External Editor on a sample.',
      actionLabel: 'Choose EXE',
      filters: [{ name: 'Windows Executable', extensions: ['exe'] }],
      legacyPicker: () => window.xleth?.launcher?.chooseExe?.(),
    }))
    if (picked) await save(picked)
  }

  return (
    <SettingsSection title="External audio editor">
      <SettingsRow
        label="Open samples in"
        description="Right-click a sample and choose Edit in External Editor. XLETH hands it a WAV and brings back what you save or export beside it."
      >
        <SettingsValue title={path || undefined}>{path ? baseName(path) : 'Windows default for .wav'}</SettingsValue>
        <Button onClick={choose}>Choose…</Button>
        {path ? <Button onClick={() => save('')} hint="Use whatever Windows opens .wav files with">Use default</Button> : null}
      </SettingsRow>
    </SettingsSection>
  )
}
