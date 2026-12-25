# GATE-12

A WCLAP port of [GATE-12](https://github.com/tiagolr/gate12) by tilr (GPL-3.0, release v1.3.3). It is not an official build.

Build: `scripts/build-port.sh ../gate12` in `circuit-forge`. No submodules are needed.

## What works

Tried by script in the kit's test page, in Chromium and WebKit:

- drawing patterns, undo and redo, the pattern buttons, choosing patterns by note or by the host: the module plays what is drawn
- the sequencer, also after reopening the editor and loading a state, and the paint mode with its own patterns
- the menu: invert, clear, loading patterns, the options, import and export
- saving and loading the state with the editor open
- the UI scale and resizing, and the size after reopening
- the MIDI and audio triggers, the display of the bands
- the module with a signal in the sidechain: it triggers with Sidechain on, and not with it off
- MIDI output: the notes of the audio trigger, and the CC that follows the gate
- the tempo: without a transport, stopped, and playing at 90 and 120 bpm
- editing before the host runs any audio, and starting the audio after that
- choosing patterns, drawing and loading a state while the host has stopped the audio: a chosen pattern then changes after about
  0.3 s, or one second if the host runs nothing at all
- Pattern Sync, with the editor open and closed

The editor was compared with pictures the unchanged original drew natively, as the ones in `doc` show an older version. The only
difference seen is the corner for resizing, which the port adds.

The sound was compared natively with the unchanged original: 640 renders and the states are identical to the bit.

## What doesn't

- Paint patterns, the UI scale and the editor's size are settings of the plugin, not part of the state. They are only kept
  between sessions if the host gives the plugin a folder.
- Until the host runs audio for the first time, the editor shows the default paint patterns and size, and changes to them are
  dropped when the module's own arrive.
- The waves and levels in the editor are updated about 30 times a second.
- Changing patterns and some settings allocates memory or waits for a lock on the audio thread, as in the original.

Not tested: the page in a native host, long sessions, the drum mode of the audio trigger by ear.

## What was changed

- `createEditor()` returns nothing with `GATE12_HEADLESS`: `module.wasm` plays and has no editor, `ui.wasm` holds a second
  processor that is only edited and shown.
- `getPattern()` and `Pattern::setPoints()` were added, to send patterns between the two.
- `Pattern::buildSegments()` builds the segments before it takes the lock, so that the audio thread waits less.
- Import and export are left out of the module, the editor does them.

## Licences in the source tree

- The Ubuntu font is under the Ubuntu Font Licence 1.0.
- `Pattern::get_y_curve()` is based on SimpleSide (GPL-3.0).
- `Splitter.h` is based on JSFX: 12 and 24 dB on the Linkwitz-Riley splitter by lewloiwc (CC0), 6 dB on the 3-band splitter by
  LOSER, whose licence we have not found.
