# Glossary

The words XLETH's interface uses, one plain definition each. Hints in the app read the same
lines from `ui/src/glossary.js`; change both together.

| Term | Meaning |
|---|---|
| **PanCrop** | How the source picture is framed inside its layer (fit, zoom, centre, rotation) and how solid it is. Moves the picture, not the layer. |
| **Track Motion** | Where the layer itself sits and moves on the canvas. Moves the layer, not the picture inside it. |
| **Reel** | The row under a pattern track in Motion view that shows the video events its notes play. Read only: change the notes to change it. |
| **Speaker and eye** | A track's two switches in its header. The speaker is whether you hear it, the eye is whether its picture shows. Right-click the speaker to solo. (In code: the Pearl.) |
| **Hit curve** | PanCrop motion that restarts on every note of a pattern source, such as a punch-in on each hit. |
| **Sweep** | A move that runs across a stretch of notes. Zoom multiplies each note's framing; centre and rotation add to it. |
| **Follow / Nudge / Own** | How a note uses the hit curve. Follow plays it as is, Nudge adds the note's own keys on top, Own uses only the note's keys. |
| **Voice clone** | An extra layer of a track that shows one voice of its chords, or a delayed trail of it. |
| **Pattern source** | The sample a pattern track's notes play, as the Inspector edits it. Its PanCrop applies to every note that plays it on that track. |
| **Placement** | One block of a pattern in the arrangement. A pattern placed several times shows ×N; an edit changes every placement until you Make unique. |
