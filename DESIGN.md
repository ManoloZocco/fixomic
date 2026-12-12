---
name: fixomic
description: Menu-bar extra that cleans the mic and publishes it as fixomic Mic; the panel is the voice's route.
colors:
  ground-light: "#f6f7f9"
  ground-dark: "#1b1e23"
  ink-light: "#1b1e23"
  ink-dark: "#eef0f3"
  ink-secondary-light: "#545b66"
  ink-secondary-dark: "#a4aab4"
  ink-tertiary-light: "#6a727e"
  ink-tertiary-dark: "#7f8692"
  hairline-light: "#e1e4e8"
  hairline-dark: "#2e3239"
  track-light: "#e1e4e8"
  track-dark: "#2e3239"
  switch-off-light: "#c9ced5"
  switch-off-dark: "#3b4048"
  control-light: "#ffffff"
  control-dark: "#2e3239"
  control-edge-light: "#c9ced5"
  control-edge-dark: "#3b4048"
  hover-light: "#eceef1"
  hover-dark: "#24282e"
  accent-light: "#2d6bdf"
  accent-dark: "#4a8cff"
  line-active-light: "#1e9a52"
  line-active-dark: "#3cc572"
  line-waiting-light: "#6a727e"
  line-waiting-dark: "#7f8692"
  line-bypass-light: "#b87900"
  line-bypass-dark: "#f0b43c"
  line-problem-light: "#d2342b"
  line-problem-dark: "#ff6259"
typography:
  title:
    fontFamily: "system-ui (SF Pro)"
    fontSize: "15pt"
    fontWeight: 600
  body:
    fontFamily: "system-ui (SF Pro)"
    fontSize: "13pt"
    fontWeight: 400
  body-strong:
    fontFamily: "system-ui (SF Pro)"
    fontSize: "13pt"
    fontWeight: 500
  caption:
    fontFamily: "system-ui (SF Pro)"
    fontSize: "11.5pt"
    fontWeight: 400
  micro:
    fontFamily: "system-ui (SF Pro)"
    fontSize: "10pt"
    fontWeight: 500
rounded:
  panel: "14pt"
  notice: "8pt"
  button: "6pt"
  pill: "10pt"
spacing:
  edge: "16pt"
  group: "12pt"
  row: "4pt"
components:
  switch-on:
    backgroundColor: "{colors.accent-light}"
    rounded: "{rounded.pill}"
    width: "34pt"
    height: "20pt"
  switch-off:
    backgroundColor: "{colors.switch-off-light}"
    rounded: "{rounded.pill}"
    width: "34pt"
    height: "20pt"
  button-push:
    backgroundColor: "{colors.control-light}"
    textColor: "{colors.ink-light}"
    typography: "{typography.caption}"
    rounded: "{rounded.button}"
    height: "24pt"
  button-flat:
    textColor: "{colors.ink-light}"
    typography: "{typography.body}"
    rounded: "{rounded.button}"
    height: "28pt"
  button-flat-hover:
    backgroundColor: "{colors.hover-light}"
  notice:
    textColor: "{colors.ink-light}"
    typography: "{typography.caption}"
    rounded: "{rounded.notice}"
    padding: "8pt 12pt"
  segmented-track:
    backgroundColor: "{colors.hover-light}"
    rounded: "{rounded.button}"
    height: "24pt"
  segmented-selected:
    backgroundColor: "{colors.control-light}"
    textColor: "{colors.ink-light}"
    typography: "{typography.caption}"
    rounded: "{rounded.button}"
  choice-row:
    textColor: "{colors.ink-light}"
    typography: "{typography.body}"
    height: "28pt"
  choice-row-hover:
    backgroundColor: "{colors.hover-light}"
---

# Design System: fixomic

Source of truth: `src/ui/Theme.{h,cpp}` (palettes, fonts, switch and buttons),
`src/ui/MainPanel.{h,cpp}` (route strip, meters, notices, layout), `src/ui/PanelParts.{h,cpp}` (choice
list, segmented control), `src/ui/SettingsPanel.{h,cpp}`, `src/ui/Onboarding.{h,cpp}` and `src/ui/VoiceEditor.{h,cpp}`
(fixomic Voce's editor). Tokens above give the light
value; each `-dark` sibling is its dark counterpart. Rendered: `docs/screenshots/`.

## Overview

**Creative North Star: "The Voice's Route"**

fixomic lives in the menu bar and is opened for seconds: is my voice going out clean, and if not,
why. The panel answers like a metro route strip above a train door: one line, four stations
(Microfono, Eco, Catena, fixomic Mic), drawn in the ink of the current state. Filled stations
process the voice, hollow ones are skipped, a barred red one is where the problem is. Everything
else on the panel is a native macOS control in service of that line.

It is a working tool, not a mixer: the spec's anti-goal is "a DAW", so there are no cards, no
knobs, no meters with peak-hold LEDs. Type carries the hierarchy, hairlines separate groups, and
colour is spent only on state.

**Key Characteristics:**
- One state sentence, the largest text on the panel, in plain ink.
- The route strip is the one signature move; the level meters share its ink.
- Native switches and buttons; system font; follows light / dark.
- What global bypass skips (echo cancellation, chain) recedes to 45 % opacity but stays operable.

## Colors

Restrained, cool neutrals from a single stepped ramp per appearance, four state inks, one accent.

### Primary
- **Switch Blue** (#2d6bdf / dark #4a8cff): switches that are on, the filled part of a slider,
  keyboard focus rings, the progress bar of fixomic Voce's "Impara". Nothing else.

### State inks (the route line and the meters)
- **Line Green** (#1e9a52 / #3cc572): Running; in fixomic Voce's editor, the module indicators (the
  gate open, the gain a module takes off).
- **Line Slate** (#6a727e / #7f8692): Idle, Starting, waiting for a permission prompt.
- **Line Amber** (#b87900 / #f0b43c): global bypass; also the tint of warning notices (degraded).
- **Line Red** (#d2342b / #ff6259): MicMissing, DriverMissing, UnsupportedSampleRate, Error; a
  clipping meter; the closed station and its label; a plugin that could not be added (picker); in the
  settings, a microphone without 48 kHz, a microphone that clips (the caption under its level), a
  failed driver operation or login-item change; a blocked (denied) step of the first-run guide; why
  fixomic Voce's "Impara" failed.

### Neutral
- **Cool Paper** (#f6f7f9) / **Night Platform** (#1b1e23): panel ground.
- **Ink** (#1b1e23 / #eef0f3): primary text. **Secondary Ink** (#545b66 / #a4aab4): labels,
  breakdown lines. **Tertiary Ink** (#6a727e / #7f8692): meter numerals, skipped stations (≥ 4.5:1), the
  scrollbar thumb of fixomic Voce's editor.
- **Hairline / Track** (#e1e4e8 / #2e3239): separators and meter tracks.

### Named Rules
**The Reserved Ink Rule.** A state ink appears only where it encodes state: the route line, its
stations, the meter fill, a closed station's label, the warning tint. Never decoration.

**The One Ramp Rule.** Every grey is a step of the appearance's neutral ramp
(`kLightRamp` / `kDarkRamp` in Theme.cpp); no ad-hoc greys.

## Typography

**Font:** the macOS system UI font (SF Pro), through `juce::Font::getSystemUIFontName()`. One
family; weight and size make the steps.

### Hierarchy
- **Title** (600, 15 pt): the state sentence; wraps, up to four lines for long errors.
- **Body** (400, 13 pt): row labels (Ingresso, Cancellazione eco, Latenza), flat buttons.
- **Body Strong** (500, 13 pt): values (total latency) and the Catena heading.
- **Caption** (400, 11.5 pt): secondary lines, notices, push buttons.
- **Micro** (500, 10 pt): station names, meter numerals.

Italian decimal comma in every number ("30,1 ms"); a real minus sign (−40) on the meter scale; an
em dash "—" is the placeholder for a value not measured yet.

## Layout

360 pt wide, 16 pt edges, height follows the content (≈ 400–430 pt; notices add rows, each plugin
adds a 32 pt row, the plugin picker ≈ 650 pt, the settings ≈ 680–760 pt, the first-run guide ≈ 280–
360 pt). Order is
fixed by the spec: state sentence + bypass switch, route strip, notices, levels, echo
cancellation, chain, latency, footer (Impostazioni… left, Esci right, text aligned to the content
edges). Groups are separated by 12 pt, a 1 px hairline, 12 pt. Labels left, controls and values
right-aligned on one row. The panel opens centred under the menu-bar icon, 6 pt below the menu bar.
It is never taller than the display (8 pt from its bottom): a longer panel scrolls inside the
window with the trackpad, without a scrollbar, its rounded ground following the visible part.

## Elevation & Depth

Flat. The only depth is the window's native shadow (the panel is a borderless, non-opaque window
with a 14 pt rounded ground and a 1 px edge: black 12 % / white 14 %) and the switch knob's soft
shadow. No shadows inside the panel.

## Shapes

Rounded rectangles only: panel 14 pt, notices 8 pt, buttons 6 pt, switch and meter bars fully
rounded. Station markers are 11 pt circles with a 2 pt ring of ground where they sit on the line.

## Components

- **Route strip** (`RouteStripView`): 3 pt line between the first and last station in the state
  ink; InService = filled marker, Skipped = hollow 2 pt ring + tertiary label, Closed = red disc
  with a ground-coloured "no entry" bar + red label.
- **Level meter** (`LevelMeter`): 6 pt bar on −60…0 dBFS, ruled at −40 / −20 / −10 dB by notches in
  the ground colour; fill in the state ink while Running, red when ≥ −1 dBFS; empty otherwise. The
  numerals sit under the second meter only.
- **Switch** (`Theme::drawToggleButton`): 34 × 20 pt, accent when on, ramp step when off, white
  knob; focus ring in accent at 45 %; 40 % when disabled. The button text is its accessible name.
- **Push button**: control fill, 1 px edge, 6 pt radius, caption text; hover / pressed overlay ink
  at 5 % / 10 %.
- **Flat button** (`fixomic.style = flat`): text only (Body); hover fill = hover step. `flat-caption`:
  the same at caption size, beside a push button ("Salta").
- **Notice** (`NoticeRow`): amber tint (13 % light / 16 % dark) at 8 pt radius, caption text, an
  "Apri Impostazioni" push button when a System Settings pane fixes it (a denied or silent system
  audio tap; none when the tap could not be created). More than two startup
  warnings merge into one row ("N avvisi all’avvio: …") elided with "…" at three lines.
- **Chain list** (`ChainList`): 32 pt rows in signal order, no boxes. Left to right: a drag handle
  (2 × 3 tertiary dots), the name (Body; secondary ink when bypassed, tertiary when missing; a click
  opens the editor, with the flat button's hover fill hugging the name), a caption at the right
  (the plugin's latency in ms when above 0, "In bypass", "Plugin non trovato"), a switch (on = the
  plugin processes; none for a missing plugin) and a × remove button (secondary ink, flat hover, no
  confirmation). Dragging dims the row to 35 % and marks the drop gap with a 2 pt line in ink that
  starts at a 7 pt ring under the handles; no line where the row would not move, nor away from the
  list (more than a row above or below, or past the panel's sides), where a release cancels; Esc
  cancels too. Under the rows
  the "+ Aggiungi plugin" flat button; with no plugins a caption line invites to add one first.
- **Plugin picker** (`PluginPicker`): replaces the Catena section in place (never a window). A
  header with a ‹ back button and "Aggiungi plugin" (Body Strong), "Cerca nuovi plugin" (flat) at
  the right; a search field with the push button's fill, edge and 6 pt radius, a tertiary
  magnifier and an accent focus ring; 6.5 rows of 28 pt (a cut row says it scrolls), the hovered /
  selected one on the hover step, the manufacturer · format in secondary caption at the right; one
  caption status line under it ("Scansione in corso…", or "Impossibile caricare «nome»." in Line
  Red; why it failed goes to the log, never to the panel). The list's
  place says "Nessun plugin trovato", or invites a scan when the catalog is empty. Esc or ‹ go back.
- **Settings** (`SettingsPanel`): "Impostazioni…" replaces the whole panel with it (never a window);
  "‹ Impostazioni" header (Body Strong), then groups between hairlines: **Microfono** (Body Strong)
  over a choice list of the input devices (the configured one checked; "<nome> — non collegato" in
  secondary ink while unplugged) and, for a device with more than one input, "Canale" over a
  segmented control; while the configured one is connected, "Volume" (Body, 72 pt label column) with
  the slider over its macOS input volume and its decibels at the right in secondary ink ("+12 dB",
  "0 dB", "−8 dB"; "46%" for a device that states none), then "Livello" with a level meter whose bar
  starts where the slider's track does, then one caption: "Il segnale satura: …" in Line Red while it
  clips, otherwise in secondary ink why there is no slider, that the level shows only while an app
  uses fixomic Mic, or that the volume is the one every app shares; **Frequenza di campionamento** with "48 kHz" right-aligned in secondary ink
  (information, not a control; the UnsupportedSampleRate sentence in Line Red under it) and
  **Buffer** over a segmented control "64 · 1,3 ms | 128 · 2,7 ms | 256 · 5,3 ms"; **Avvio
  all’accesso** with a switch (why it failed in Line Red under it); **Driver** with its status at the
  right ("Installato · v0.1.0" / "Non installato"), push buttons "Installa driver" or "Aggiorna
  driver (vX → vY)" and "Disinstalla driver", the latter confirmed inline (a caption sentence, then
  "Disinstalla" / "Annulla"), one caption line for "Operazione in corso…" (buttons at 40 %), the
  result, or the error in Line Red (a result that arrived while the view was closed shows at its next
  opening, once); **Permessi** with "Consentito / Negato / Non ancora chiesto" for the microphone and
  "Consentito / Negato / Non noto / Probabilmente negato" for system audio (never "denied" when
  unknown; a caption note says macOS does not tell); under the microphone a "Consenti il microfono"
  push button while macOS has not asked (System Settings does not list fixomic yet), "Apri
  Impostazioni di Sistema" once denied; under system audio "Apri Impostazioni di Sistema" unless
  granted; then "Rivedi la configurazione iniziale" (flat). Esc or ‹
  go back to the panel.
- **First-run guide** (`Onboarding`): replaces the whole panel; "‹ Configurazione iniziale", a
  caption line, then the four steps as a vertical route: 18 pt stations on a 2 pt track-coloured
  line, each with a 2 pt ring of ground. Done = filled in ink with a ground check, what was set up
  under the name in secondary caption; open = 2 pt ink ring with its number, the name in Body
  Strong, its explanation in secondary caption and its actions (a push button: ask, open System
  Settings, install, "Fine"; "Salta" after it, flat at the button's caption size; the microphone
  choice list for step 1; above the buttons, one caption line in Line Red for a driver error or "La
  richiesta non è riuscita: riprova." after a failed system audio request); to do = 1.5 pt tertiary
  ring and number, name in secondary ink; blocked = Line Red disc with a ground "!". Panel-only, no
  modal: it keeps the panel up while the app loses focus to a system prompt. It opens by itself only
  on a first launch (no config, or an old one never set up); closed early, it is only the reminder
  row from then on.
- **Slider** (`Theme::drawLinearSlider`; the microphone's volume in the settings, fixomic Voce's
  parameters in its editor): a 4 pt fully rounded track in the track step, filled in the accent up to
  a 16 pt white knob with a 1 px control edge and the switch knob's soft shadow; a range on both
  sides of zero (an EQ gain) fills from 0 to the knob instead (`Theme::kFillFromProperty`); focus ring
  in accent at 45 %; no text box, no scroll-wheel control (the panel scrolls with the trackpad).
- **Choice list** (`ChoiceList`): 28 pt rows reaching the flat inset past the content edges; a 1.6 pt
  ink check at the content edge on the chosen row, the text 20 pt in (Body; secondary ink when
  dimmed); the flat button's hover fill; rows are radio buttons for accessibility.
- **Segmented control** (`SegmentedControl`): equal segments on a 24 pt track of the hover step, at
  most four per line (more wrap); the chosen one raised in the push button's fill and 1 px edge,
  caption text in ink, the others in secondary ink with the push button's hover overlay. Fitted to
  its text (`setFitsText`, fixomic Voce's presets): each segment as wide as its name plus an equal
  share of the spare width, all on one line; equal segments again when the names do not fit.
- **Tooltip** (`Theme::drawTooltip`, fixomic Voce's editor only; the panel has none): caption text in
  ink on the push button's fill with its 1 px edge, square corners, 8 × 5 pt padding, at most 280 pt
  wide with balanced lines. A plugin window has no tooltip window of its own: the editor owns one.
- **Setup reminder**: while the guide is not done, the first notice reads "La configurazione
  iniziale non è completa." with a "Completa la configurazione" push button (same amber tint: the
  setup is degraded).
- **Clipping notice**: while the microphone clips (three 200 ms readings with a block at or above
  −1 dBFS within 10 s; gone 30 s after the last, so it holds across the pauses of a conversation),
  the notice after the setup reminder reads "Il microfono satura: chi ti ascolta sente la voce
  distorta." with a "Regola il volume" push button that opens the settings; for a microphone macOS
  cannot set, the sentence says to lower it on the microphone or in its app, without a button. Once
  on screen it stays while the panel is open on the main page (the rows under it never jump during
  a call). fixomic never lowers the volume by itself. The slider sets only the gain of the channel
  fixomic captures (the device's main volume, else that channel's own; never another input's).
- **Menu-bar icon** (`TrayIcon::iconImage`): template image, 20 pt at 2x, 1.5 pt strokes: filled
  microphone (active), outline (waiting), outline crossed by a bar with cut-outs (bypass), outline
  with a knocked-out "!" badge (problem). While the microphone clips, the active and bypass icons
  carry the same "!" badge and the tooltip reads "fixomic — il microfono satura".

## fixomic Voce editor

`VoiceEditor`, the editor of the built-in plugin, in its own plugin window beside the panel (like any
plugin's), in the panel's design: same ground, type, switches, buttons, 16 pt edges, hairlines
between groups. A parameter sheet is denser than the panel: groups are 10 pt / hairline / 10 pt and
the 24 pt rows (the settings' slider and switch height) touch, a module's header row included. 420 pt
wide; the height follows the content (≈ 850 pt with "Avanzate" closed) down to 8 pt above the bottom
of the usable area of the display the window is on, followed as the window moves (never under 240
pt). Beyond that the content scrolls with the trackpad and a scrollbar says so: JUCE's thumb in
Tertiary Ink, no track, the content narrowed by its width so nothing sits under it. Opening
"Avanzate" scrolls its row, the first heading and that module's parameters into view; keyboard focus
(Tab) on a control below the fold scrolls it in, as the panel brings its picker in. Rendered:
`docs/screenshots/voice-editor-{light,dark}.png`.

- **Obiettivo** (Body Strong) over the four presets in a segmented control fitted to their names.
  While the user has moved a parameter, "(modificato)" in secondary Body after the heading and a
  "Ripristina" flat caption button at the right; choosing the preset again does the same.
- **Impara**: one row of push buttons, then what Learn says, nothing else moving. Idle: "Impara la mia
  voce" (its tooltip says when to repeat it) over the status row in secondary caption ("Regolato
  sulla tua voce · <microfono> · 7 dic" / "Non ancora regolato su questo microfono"). Listening:
  "Annulla" over a Body line ("Resta in silenzio…", "Leggi ad alta voce, con la voce di sempre:"),
  the sentence to read in Title between «», a 4 pt progress bar (track step, accent fill) and, while
  reading, "Livello" with a level meter as in the settings. Analysing: "Analizzo la tua voce…".
  Done: "Fatto" / "Annulla" over the status row and the notes in ink caption, one per line. Failed:
  "Riprova" / "Chiudi" over the reason in Line Red caption (an action that failed, as the settings
  do; not an amber notice, which is for a degraded state).
  After a successful Learn the done view opens with a listen row (below) over "Fatto" / "Annulla": the
  before and after of the 10 s reading, gone as soon as a new take replaces it. While Voce gets no audio (bypassed in the chain or with the
  whole panel) "Impara la mia voce" is off, and says why in its tooltip.
- **Prova la tua voce**, under a hairline: the title in Body Strong, "Registra una frase qualsiasi e
  ascolta la differenza mentre regoli" in secondary caption, then one of three states, nothing else
  moving. Empty: "Registra" (off while Learn captures or Voce gets no audio; the reason, e.g. "Attiva
  fixomic Voce nella catena per registrare", under its button in secondary caption; also over an existing
  recording). Recording: "Stop", the
  time "0:07 / 0:30" in secondary Body and "Livello" with the level meter as in Learn; it stops by itself at
  30 s. Ready: the listen row over "Nuova registrazione". A recording that failed says why above the
  button in Line Red caption (an action that failed); the earlier recording, if any, stays.
  **Listen row**: "Ascolta:" (Body) and two push buttons, "Originale" and "Con fixomic Voce", each with a
  play triangle before its text; the one that plays shows a stop square and the pressed fill. Clicking
  it again stops, the other switches at the same point. Under them the position as a 4 pt bar (the
  progress bar's) with "0:04 / 0:10" in secondary caption at its right, and, while it plays, one caption
  line in Line Red, very visible: "Mentre ascolti, chi è in chiamata non ti sente" when an app is reading
  fixomic Mic, "Mentre ascolti, fixomic Mic è in silenzio" when none is. With Voce off, "fixomic Voce è
  disattivato: in chiamata non si sente" in secondary caption; the buttons stay on. The buttons are off
  while a capture runs and when the app has no preview to offer. Registra, "Nuova registrazione" and
  "Impara la mia voce" end the playback first.
- **The five modules** (Gate, EQ, Compressore, De-esser, Protezione picchi), each a group: the name in
  Body Strong with a one-line tooltip, the module's switch at the right and, left of it, a 48 pt
  indicator in Line Green: the gate an 11 pt dot, filled while the voice passes, a 2 pt tertiary ring
  while closed; the compressor, de-esser and peak protection a 6 pt bar on the track step, filled by
  the gain taken off (full at 12 dB, nothing under 0,5 dB, a readable fall); no indicator for the EQ,
  none while the module is off; while no audio flows, the ring and empty tracks. Under it the main
  controls (spec section 5): label (Body) in a column sized by the longest one, slider, value in
  secondary ink right-aligned (64 pt) in Italian units ("−45 dB", "+2,5 dB", "3:1", "5,5 kHz",
  "120 ms", "0,9"); a switch row for an on/off parameter ("Taglio bassi"). A module that is off, and the
  cut frequency while the cut is off, recede to 45 % and stay operable. One convention for reductions,
  as the indicators: a positive amount whose fill grows to the right. The gate's "Riduzione" (a gain
  of −80…−3 dB) reads "15 dB" on a 3…80 dB slider; the de-esser's "Riduzione massima" is an amount
  already (0…18 dB). A double click does not jump to a parameter's default (it is not the preset's
  value).
- **Avanzate**: a flat disclosure row (chevron right / down, Body), closed at first; open, every other
  parameter, under a caption heading per module.

## Do's and Don'ts

- Do keep every control a standard macOS one (switch, button, menu).
- Do let the route strip and the meters carry state colour; keep text in ink.
- Do show "—" for a value not measured yet, never "nan" or 0.
- Don't add cards, boxed rows or coloured side stripes; groups are space and hairlines.
- Don't add mixer devices to the panel (faders, knobs, peak LEDs, dB readouts that flicker at 30 Hz).
  The one slider, the microphone's macOS volume, lives in the settings, beside its level. fixomic
  Voce's editor is a plugin's own window, opened from the chain on purpose: its sliders are the
  exception, and still no knobs, no peak LEDs and no numbers that move by themselves.
- Don't use a state ink for anything that is not state.
